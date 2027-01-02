// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/migrate.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cerrno>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "bedrock/ret_check.h"
#include "bedrock/span_of.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "dcfs/cache_mark.h"
#include "dcfs/device_id.h"
#include "dcfs/file_handle.h"
#include "dcfs/held_mounts.h"
#include "dcfs/testonly/schema_before_mark.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "sqlite3.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Ne;
using ::testing::Not;
using ::testing::SizeIs;

// The last schema whose caches this build does not keep.
constexpr int kTooOld = OldestKept(kSchemaVersion, kSchemaSteps) - 1;

SourceIdentity TestSource(uint8_t fill) {
  SourceIdentity id;
  id.uuid.fill(fill);
  return id;
}

RootIdentity TestRoot() {
  constexpr uint8_t kAnyByte = 0xAB;
  return RootIdentity{.source = TestSource(kAnyByte),
                      .backing_ino = 2,
                      .backing_gen = 0,
                      .btime = std::nullopt};
}

absl::StatusOr<int64_t> CountRows(sqlite3::Connection &db,
                                  std::string_view from_where) {
  ASSIGN_OR_RETURN(
      sqlite3::Statement * stmt,
      db.Prepared(absl::StrCat("SELECT COUNT(*) FROM ", from_where)));
  ASSIGN_OR_RETURN(bool has_row, stmt->Step());
  RET_CHECK(has_row);
  int64_t count = stmt->Column<int64_t>(0);
  RETURN_IF_ERROR(stmt->Reset());
  return count;
}

class MigrateTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(db_,
                         sqlite3::ConnectionFactory{.path = ":memory:"}.Open());
  }

  sqlite3::Connection db_;
};

TEST_F(MigrateTest, FreshDatabaseMigratesAndSeedsRoot) {
  RootIdentity root = TestRoot();
  ASSERT_THAT(Migrate(db_, root), IsOk());

  EXPECT_THAT(GetSchemaVersion(db_), IsOkAndHolds(kSchemaVersion));

  ASSERT_OK_AND_ASSIGN(SourceIdentity source, GetSourceIdentity(db_));
  EXPECT_EQ(source, root.source);

  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * stmt,
      db_.Prepared("SELECT fuse_gen, backing_ino, backing_gen, attrs_valid "
                   "FROM inodes WHERE id = 1"));
  ASSERT_THAT(stmt->Step(), IsOkAndHolds(true));
  EXPECT_EQ(stmt->Column<int64_t>(0), 0);
  EXPECT_EQ(stmt->Column<uint64_t>(1), root.backing_ino);
  EXPECT_EQ(stmt->Column<uint64_t>(2), root.backing_gen);
  EXPECT_THAT(stmt->ColumnInRange<bool>(3), IsOkAndHolds(false));
  ASSERT_THAT(stmt->Step(), IsOkAndHolds(false));

  EXPECT_THAT(CountRows(db_, "directories WHERE inode = 1"), IsOkAndHolds(1));
}

// The salts of the WAL header in `db`'s WAL file as it is now: bytes 16 to
// 23, which every frame must repeat to be valid
// (https://sqlite.org/fileformat2.html#walformat). Read through SQLite's own
// handle of the file (SQLITE_FCNTL_JOURNAL_POINTER, as
// Connection::MakeDurable reaches it); a WAL shorter than its header is an
// error (xRead's SQLITE_IOERR_SHORT_READ).
absl::StatusOr<std::string> WalSalts(sqlite3::Connection &db) {
  constexpr int kSaltsOffset = 16;
  constexpr int kSaltsSize = 8;
  sqlite3_file *wal = nullptr;
  RET_CHECK_EQ(
      sqlite3_file_control(db.Get(), "main", SQLITE_FCNTL_JOURNAL_POINTER,
                           static_cast<void *>(&wal)),
      SQLITE_OK);
  RET_CHECK(wal != nullptr && wal->pMethods != nullptr) << "no WAL is open";
  std::string salts(kSaltsSize, '\0');
  RET_CHECK_EQ(
      wal->pMethods->xRead(wal, salts.data(), kSaltsSize, kSaltsOffset),
      SQLITE_OK)
      << "the WAL holds no header";
  return salts;
}

// A start refuses at once while an administrator's sqlite3 session has the
// database open, and says so: the instance lock shows no such program.
// No proof: none was tried, as SQLite's own locks decide which error it is.
TEST(OpenCacheDatabaseTest, SaysThatAnotherProgramHasTheDatabaseOpen) {
  std::string path =
      absl::StrCat(::testing::TempDir(), "open_elsewhere.sqlite");
  ASSERT_OK_AND_ASSIGN(sqlite3::Connection session,
                       sqlite3::ConnectionFactory{.path = path}.Open());
  ASSERT_THAT(session.Exec("CREATE TABLE t (x INTEGER)"), IsOk());
  EXPECT_THAT(OpenCacheDatabase(path),
              StatusIs(absl::StatusCode::kUnavailable,
                       AllOf(HasSubstr("database is locked"),
                             HasSubstr("another program"), HasSubstr(path))));
  ASSERT_THAT(session.Close(), IsOk());
  EXPECT_THAT(OpenCacheDatabase(path), IsOk());
}

// The first commit of a start that finds frames in the WAL, as any start
// after an unclean stop does, writes them under a new WAL header: Migrate
// begins with a TRUNCATE checkpoint, so that commit (here Migrate's own, an
// older cache started fresh) restarts the WAL with new salts. A crash's lost
// frames, of the old salts, can then never chain from what this run writes,
// even if it writes the very bytes a lost commit did
// (formal/cachefs_wal.tla, OpenRestart;
// known_bugs/cachefs_wal_no_ckpt_at_open).
TEST(MigrateWalTest, TheFirstCommitOfAStartWritesANewWalHeader) {
  // gtest's TempDir is TEST_TMPDIR, with a slash.
  std::string path =
      absl::StrCat(::testing::TempDir(), "first_commit_new_header.sqlite");
  std::string last_run_salts;
  {
    ASSERT_OK_AND_ASSIGN(sqlite3::Connection last_run,
                         sqlite3::ConnectionFactory{.path = path}.Open());
    ASSERT_THAT(Migrate(last_run, TestRoot()), IsOk());
    ASSERT_THAT(last_run.Exec(absl::StrCat(
                    "UPDATE cache_state SET schema_version = ", kTooOld)),
                IsOk());
    ASSERT_OK_AND_ASSIGN(last_run_salts, WalSalts(last_run));
    // A stop with no checkpoint: closing the last connection otherwise
    // checkpoints and deletes the WAL (SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE,
    // sqlite3.h).
    ASSERT_EQ(sqlite3_db_config(last_run.Get(),
                                SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE, 1, nullptr),
              SQLITE_OK);
  }

  ASSERT_OK_AND_ASSIGN(sqlite3::Connection db,
                       sqlite3::ConnectionFactory{.path = path}.Open());
  ASSERT_THAT(Migrate(db, TestRoot()), IsOk());

  EXPECT_THAT(GetSchemaVersion(db), IsOkAndHolds(kSchemaVersion))
      << "Migrate committed the fresh start";
  EXPECT_THAT(WalSalts(db), IsOkAndHolds(Ne(last_run_salts)));
}

TEST_F(MigrateTest, MigratingAgainIsANoOp) {
  RootIdentity root = TestRoot();
  ASSERT_THAT(Migrate(db_, root), IsOk());

  ASSERT_OK_AND_ASSIGN(SourceIdentity device_before, GetSourceIdentity(db_));
  ASSERT_OK_AND_ASSIGN(int64_t inodes_before, CountRows(db_, "inodes"));
  ASSERT_OK_AND_ASSIGN(int64_t dirs_before, CountRows(db_, "directories"));

  ASSERT_THAT(Migrate(db_, root), IsOk());

  EXPECT_THAT(GetSourceIdentity(db_), IsOkAndHolds(device_before));
  EXPECT_THAT(CountRows(db_, "inodes"), IsOkAndHolds(inodes_before));
  EXPECT_THAT(CountRows(db_, "directories"), IsOkAndHolds(dirs_before));
}

// The subvolumes triggers: a row goes when its dentry is recorded present or
// absent (relisted as something else, or gone) and when the dentry is
// deleted; a dentry merely forgotten (unknown) keeps it. (That it goes with
// its parent's row is metadata_cache_test's StubsLiveWithTheirRefusals.)
TEST_F(MigrateTest, SubvolumeRowsGoWithTheirRefusals) {
  ASSERT_THAT(Migrate(db_, TestRoot()), IsOk());
  auto add = [&](std::string_view name_hex, int64_t id) {
    ASSERT_THAT(db_.Exec(absl::StrCat(
                    "INSERT INTO dentries (parent, name, state, inode) "
                    "VALUES (1, x'",
                    name_hex, "', 'refused', NULL)")),
                IsOk());
    ASSERT_THAT(db_.Exec(absl::StrCat("INSERT INTO subvolumes VALUES (1, x'",
                                      name_hex, "', ", id,
                                      ", 7, 16877, 2, 0, 0, 0, 0, 0, 4096, "
                                      "0, 0, 0, 0, 0, 0, 0, 0)")),
                IsOk());
  };
  // Subvolumes' ids count up from the lowest.
  constexpr int64_t kFirst = std::numeric_limits<int64_t>::min();
  constexpr int64_t kThird = kFirst + 2;
  constexpr int64_t kFourth = kThird + 1;
  add("61", kFirst);
  add("62", kFirst + 1);
  ASSERT_THAT(CountRows(db_, "subvolumes"), IsOkAndHolds(2));
  ASSERT_THAT(db_.Exec("UPDATE dentries SET state = 'unknown' "
                       "WHERE name = x'61'"),
              IsOk());
  EXPECT_THAT(CountRows(db_, "subvolumes"), IsOkAndHolds(2));
  ASSERT_THAT(db_.Exec("UPDATE dentries SET state = 'absent' "
                       "WHERE name = x'61'"),
              IsOk());
  EXPECT_THAT(CountRows(db_, "subvolumes"), IsOkAndHolds(1));
  ASSERT_THAT(db_.Exec("DELETE FROM dentries WHERE name = x'62'"), IsOk());
  EXPECT_THAT(CountRows(db_, "subvolumes"), IsOkAndHolds(0));
  // ... and a forgotten one deleted (a relisting that does not find it).
  add("65", kFourth);
  ASSERT_THAT(db_.Exec("UPDATE dentries SET state = 'unknown' "
                       "WHERE name = x'65'"),
              IsOk());
  ASSERT_THAT(db_.Exec("DELETE FROM dentries WHERE name = x'65'"), IsOk());
  EXPECT_THAT(CountRows(db_, "subvolumes"), IsOkAndHolds(0));
  // A refused dentry staying refused keeps its row.
  add("63", kThird);
  ASSERT_THAT(db_.Exec("UPDATE dentries SET state = 'refused' "
                       "WHERE name = x'63'"),
              IsOk());
  EXPECT_THAT(CountRows(db_, "subvolumes"), IsOkAndHolds(1));
  // Nodeids below 2^63 (non-negative) are not subvolumes', and a
  // generation is never 0.
  EXPECT_FALSE(db_.Exec("INSERT INTO subvolumes VALUES (1, x'64', 5, 7, "
                        "16877, 2, 0, 0, 0, 0, 0, 4096, 0, 0, 0, 0, 0, 0, 0, "
                        "0)")
                   .ok());
  EXPECT_FALSE(db_.Exec("INSERT INTO subvolumes VALUES (1, x'64', -5, 0, "
                        "16877, 2, 0, 0, 0, 0, 0, 4096, 0, 0, 0, 0, 0, 0, 0, "
                        "0)")
                   .ok());
}

class MigrateUnusableCacheTest
    : public MigrateTest,
      public testing::WithParamInterface<bedrock::NamedInput<std::string>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(MigrateUnusableCacheTest, FailsPrecondition) {
  RootIdentity root = TestRoot();
  ASSERT_THAT(Migrate(db_, root), IsOk());
  ASSERT_THAT(db_.Exec(GetParam().input), IsOk());

  EXPECT_THAT(Migrate(db_, root),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Cases, MigrateUnusableCacheTest,
                         testing::Values(
                             bedrock::NamedInput<std::string>{
                                 "WrongSchemaVersionFailsPrecondition",
                                 "UPDATE cache_state SET schema_version = 99"},
                             bedrock::NamedInput<std::string>{
                                 "MissingRootInodeFailsPreconditionAsCorrupt",
                                 "DELETE FROM inodes WHERE id = 1"}),
                         bedrock::CaseName());

TEST_F(MigrateTest, FreshDatabaseHasTypedCacheState) {
  RootIdentity root = TestRoot();
  ASSERT_THAT(Migrate(db_, root), IsOk());
  EXPECT_THAT(CountRows(db_, "cache_state"), IsOkAndHolds(1));
  EXPECT_THAT(CountRows(db_, "sqlite_master WHERE name = 'meta'"),
              IsOkAndHolds(0));
  EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(true));
  EXPECT_THAT(GetBootId(db_), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(GetMountId(db_), IsOkAndHolds(std::nullopt));

  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  ASSERT_THAT(SetBootId(db_, "abc"), IsOk());
  // chosen: above 2^63, so the column's signed storage must give it back.
  constexpr uint64_t kLargeMountId = (uint64_t{1} << 63) + 5;
  ASSERT_THAT(SetMountId(db_, kLargeMountId), IsOk());
  EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(false));
  EXPECT_THAT(GetBootId(db_), IsOkAndHolds(std::optional<std::string>("abc")));
  EXPECT_THAT(GetMountId(db_),
              IsOkAndHolds(std::optional<uint64_t>(kLargeMountId)));

  // Exactly one row, by construction.
  EXPECT_FALSE(db_.Exec("INSERT INTO cache_state (id, schema_version, "
                        "source_identity, clean_shutdown) "
                        "VALUES (2, 2, x'00', 1)")
                   .ok());
  // And typed: STRICT rejects a TEXT identity.
  EXPECT_FALSE(
      db_.Exec("UPDATE cache_state SET source_identity = 'text'").ok());
}

TEST_F(MigrateTest, MissingCacheStateRowIsCorrupt) {
  ASSERT_THAT(Migrate(db_, TestRoot()), IsOk());
  ASSERT_THAT(db_.Exec("DELETE FROM cache_state"), IsOk());
  EXPECT_THAT(GetSourceIdentity(db_),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  EXPECT_THAT(SetCleanShutdown(db_, true), testing::Not(IsOk()));
}

// Turns a freshly created current-version database back into what schema
// v1 looked like, as far as any later migration step can tell: v1 kept
// cache-wide state in a key/value `meta` table, binding every value --
// including the device id's raw bytes -- as TEXT, and dentries had no
// `refused` column (amendment 12, step 4.8) -- dropped here since this
// starts from a fresh (current-schema) database, which already has it.
absl::Status DowngradeToV1(sqlite3::Connection &db,
                           const SourceIdentity &device) {
  RETURN_IF_ERROR(db.ExecScript(
      "DROP TRIGGER inodes_delete_unknowns; "
      "DROP TRIGGER inodes_deleted_dirty; "
      "DROP TRIGGER inodes_inserted_dirty; "
      "CREATE TABLE dentries_v1 (parent INTEGER NOT NULL REFERENCES "
      "inodes (id) ON DELETE CASCADE, name BLOB NOT NULL, inode INTEGER "
      "NULL REFERENCES inodes (id) ON DELETE SET NULL, "
      "PRIMARY KEY (parent, name)) STRICT; "
      "INSERT INTO dentries_v1 SELECT parent, name, inode FROM dentries; "
      "DROP TABLE dentries; "
      "ALTER TABLE dentries_v1 RENAME TO dentries; "
      "CREATE INDEX dentries_inode ON dentries (inode); "
      "ALTER TABLE directories DROP COLUMN epoch; "
      "DROP TRIGGER subvolumes_dropped; "
      "DROP TABLE dirty; DROP TABLE cache_state; DROP TABLE xattrs; "
      "CREATE TABLE xattrs (inode INTEGER NOT NULL REFERENCES inodes (id) "
      "ON DELETE CASCADE, name BLOB NOT NULL, value BLOB NOT NULL, "
      "PRIMARY KEY (inode, name)) STRICT; "
      "CREATE TABLE meta (key TEXT PRIMARY KEY, value ANY) STRICT; "
      "INSERT INTO meta VALUES ('schema_version', '1'), "
      "('gen_counter', '12345');"));
  ASSIGN_OR_RETURN(
      sqlite3::Statement * stmt,
      db.Prepared("INSERT INTO meta VALUES ('source_device_id', ?)"));
  std::string bytes = device.Serialize();
  RETURN_IF_ERROR(stmt->Bind(1, std::string_view(bytes)));
  return stmt->ExecuteOnce();
}

// A v1 cache starts fresh: an update keeps only those from v0.3's schema on
// (IsKept). Its tables are gone and the new one holds only the root.
TEST_F(MigrateTest, AV1CacheStartsFresh) {
  RootIdentity root = TestRoot();
  ASSERT_THAT(Migrate(db_, root), IsOk());
  ASSERT_THAT(DowngradeToV1(db_, root.source), IsOk());
  ASSERT_THAT(db_.Exec("INSERT INTO inodes "
                       "(id, backing_ino, backing_gen, fuse_gen) "
                       "VALUES (7, 70, 0, 12345)"),
              IsOk());

  ASSERT_THAT(Migrate(db_, root), IsOk());

  EXPECT_THAT(GetSchemaVersion(db_), IsOkAndHolds(kSchemaVersion));
  EXPECT_THAT(CountRows(db_, "sqlite_master WHERE name = 'meta'"),
              IsOkAndHolds(0));
  EXPECT_THAT(CountRows(db_, "inodes"), IsOkAndHolds(1));
  EXPECT_THAT(CountRows(db_, "inodes WHERE id = 1 AND fuse_gen = 0"),
              IsOkAndHolds(1));
  EXPECT_THAT(GetSourceIdentity(db_), IsOkAndHolds(root.source));
  // v1 kept no clean-shutdown flag or dirty set: a sync is owed.
  EXPECT_THAT(GetSyncOwed(db_), IsOkAndHolds(true));
  ASSERT_THAT(Migrate(db_, root), IsOk());
  EXPECT_THAT(CountRows(db_, "inodes"), IsOkAndHolds(1));
}

// A root row that cannot be queried fails the start with SQLite's own error:
// only a value dcfs never writes is a damaged database's, to be deleted.
TEST_F(MigrateTest, ARootThatCannotBeQueriedIsAnError) {
  ASSERT_THAT(Migrate(db_, TestRoot()), IsOk());
  ASSERT_THAT(db_.ExecScript("DROP TRIGGER inodes_deleted_dirty;"
                             "DROP TRIGGER inodes_inserted_dirty;"
                             "ALTER TABLE inodes DROP COLUMN fuse_gen"),
              IsOk());
  EXPECT_THAT(Migrate(db_, TestRoot()),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("no such column: i.fuse_gen")));
}

// The one record of which filesystem the rows are of is no identity: nothing
// says that they are this source's, so the start is refused, and told what
// cures it, before anything changes.
TEST_F(MigrateTest, AMalformedSourceIdentityIsADamagedDatabase) {
  ASSERT_THAT(Migrate(db_, TestRoot()), IsOk());
  ASSERT_THAT(db_.Exec("UPDATE cache_state SET source_identity = x'00'"),
              IsOk());
  EXPECT_THAT(Migrate(db_, TestRoot()),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       AllOf(HasSubstr("SourceIdentity::Parse"),
                             HasSubstr("delete the database"))));
}

// The mark beside a cache (dcfs/cache_mark.h).
class MigrateMarkTest : public MigrateTest {
 protected:
  void SetUp() override {
    MigrateTest::SetUp();
    ASSERT_OK_AND_ASSIGN(dir_, syscalls::mkdtemp("/tmp/migrate_mark_XXXXXX"));
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor dir,
        BackingOpenat(DirFd::kCwd, dir_, O_RDONLY | O_DIRECTORY));
    mark_ = std::make_unique<CacheMark>(std::move(dir), "db");
  }
  void TearDown() override {
    if (mark_ != nullptr) EXPECT_THAT(mark_->Remove(), IsOk());
    EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, dir_, AT_REMOVEDIR), IsOk());
  }

  absl::Status MigrateWithMark() {
    return Migrate(db_, TestRoot(), StartFacts{.mark = mark_.get()});
  }

  std::string dir_;
  absl_nullable std::unique_ptr<CacheMark> mark_;
};

// A new cache gets its mark; one of this version that has lost it does not: a
// start has to see that first.
TEST_F(MigrateMarkTest, OnlyACacheWithNoVersionThatHasOneGetsTheMark) {
  ASSERT_THAT(MigrateWithMark(), IsOk());
  EXPECT_THAT(mark_->IsThere(), IsOkAndHolds(true));
  ASSERT_THAT(mark_->Remove(), IsOk());
  ASSERT_THAT(MigrateWithMark(), IsOk());
  EXPECT_THAT(mark_->IsThere(), IsOkAndHolds(false));
}

// Nor does a cold one in the place of that (on NFS, with nothing to compare): a
// crash may leave the old one.
TEST_F(MigrateMarkTest, AColdCacheInPlaceOfOneThatLostItsMarkGetsNone) {
  RootIdentity root = TestRoot();
  root.source = {.kind = SourceIdentity::Kind::kNfs};
  root.handle = {.handle_type = 1, .bytes = {1}};
  ASSERT_THAT(Migrate(db_, root), IsOk());
  ASSERT_THAT(SetSyncOwed(db_, false), IsOk());
  ASSERT_THAT(Migrate(db_, root, StartFacts{.mark = mark_.get()}), IsOk());
  EXPECT_THAT(GetSyncOwed(db_), IsOkAndHolds(true)) << "not cold";
  EXPECT_THAT(mark_->IsThere(), IsOkAndHolds(false));
}

// A cache of the last version without the mark keeps that version until the
// mark is there (formal/known_bugs/full_cache_version_first): the other way
// round, a crash between the two would leave a cache that seems to have lost
// it.
TEST_F(MigrateMarkTest, TheMarkIsMadeBeforeTheVersionSaysThatThereIsOne) {
  constexpr int kLastWithout = kFirstWithMark - 1;
  constexpr mode_t kDirectoryMode = 0700;
  ASSERT_THAT(Migrate(db_, TestRoot()), IsOk());
  ASSERT_THAT(db_.ExecScript(absl::StrCat(
                  kToTheSchemaBeforeTheMark,
                  "UPDATE cache_state SET schema_version = ", kLastWithout)),
              IsOk());
  // A directory in the mark's place: it cannot be made.
  std::string in_its_place = absl::StrCat(dir_, "/db", CacheMark::kSuffix);
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, in_its_place, kDirectoryMode),
              IsOk());
  EXPECT_THAT(MigrateWithMark(), Not(IsOk()));
  EXPECT_THAT(GetSchemaVersion(db_), IsOkAndHolds(kLastWithout));
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, in_its_place, AT_REMOVEDIR), IsOk());
  ASSERT_THAT(MigrateWithMark(), IsOk());
  EXPECT_THAT(GetSchemaVersion(db_), IsOkAndHolds(kSchemaVersion));
  EXPECT_THAT(mark_->IsThere(), IsOkAndHolds(true));
}

// Every fresh database owes the backing a sync before it caches anything:
// the first mount's, and one that replaces an older cache, whatever that
// cache's last run left. The backing may hold changes not yet durable (a
// run whose cache was lost or poisoned, or no dcfs at all), and a fresh
// cache has no dirty set to say which.
TEST_F(MigrateTest, EveryFreshDatabaseOwesASync) {
  ASSERT_THAT(Migrate(db_, TestRoot()), IsOk());
  EXPECT_THAT(GetSyncOwed(db_), IsOkAndHolds(true));
  ASSERT_THAT(SetSyncOwed(db_, false), IsOk());
  EXPECT_THAT(GetSyncOwed(db_), IsOkAndHolds(false));
  // An existing database of this version keeps its own.
  ASSERT_THAT(Migrate(db_, TestRoot()), IsOk());
  EXPECT_THAT(GetSyncOwed(db_), IsOkAndHolds(false));
  // An older cache whose last run ended cleanly with no dirty row.
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE cache_state SET schema_version = ",
                                    kTooOld, ", clean_shutdown = 1")),
              IsOk());
  ASSERT_THAT(Migrate(db_, TestRoot()), IsOk());
  EXPECT_THAT(GetSyncOwed(db_), IsOkAndHolds(true));
  // An older cache whose last run ended cleanly but holds a dirty row.
  ASSERT_THAT(SetSyncOwed(db_, false), IsOk());
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE cache_state SET schema_version = ",
                                    kTooOld, ", clean_shutdown = 1")),
              IsOk());
  ASSERT_THAT(db_.Exec("INSERT INTO dirty (inode, seq) VALUES (1, 1)"), IsOk());
  ASSERT_THAT(Migrate(db_, TestRoot()), IsOk());
  EXPECT_THAT(GetSyncOwed(db_), IsOkAndHolds(true));
}

// A subvolume row of an older cache does not stop it starting fresh: dropping
// its tables deletes the row, which fires the trigger that counts the dropped
// rows in cache_state (DropAllTables drops cache_state last).
TEST_F(MigrateTest, AnOlderCacheWithASubvolumeRowStartsFresh) {
  ASSERT_THAT(Migrate(db_, TestRoot()), IsOk());
  ASSERT_THAT(
      db_.ExecScript(
          "INSERT INTO dentries (parent, name, state) "
          "VALUES (1, x'73', 'refused'); "
          "INSERT INTO subvolumes (id, parent, name, fuse_gen, mode, nlink, "
          "uid, gid, rdev, size, blocks, blksize, atime_s, atime_ns, mtime_s, "
          "mtime_ns, ctime_s, ctime_ns, btime_s, btime_ns) VALUES (-5, 1, "
          "x'73', 7, 16877, 2, 0, 0, 0, 0, 0, 4096, 0, 0, 0, 0, 0, 0, 0, 0);"),
      IsOk());
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE cache_state SET schema_version = ",
                                    kTooOld)),
              IsOk());

  ASSERT_THAT(Migrate(db_, TestRoot()), IsOk());

  EXPECT_THAT(GetSchemaVersion(db_), IsOkAndHolds(kSchemaVersion));
  EXPECT_THAT(CountRows(db_, "subvolumes"), IsOkAndHolds(0));
}

// A cache of any version older than this build's starts fresh, whatever it
// holds (rows that reference one another, a run that did not end cleanly),
// for the source the new start names: its root is the only row.
TEST_F(MigrateTest, AnOlderCacheStartsFresh) {
  ASSERT_THAT(Migrate(db_, TestRoot()), IsOk());
  ASSERT_THAT(db_.Exec("INSERT INTO inodes "
                       "(id, backing_ino, backing_gen, fuse_gen) "
                       "VALUES (7, 70, 0, 12345)"),
              IsOk());
  ASSERT_THAT(db_.ExecScript("INSERT INTO dentries (parent, name, state, "
                             "inode) VALUES (1, x'64', 'present', 7); "
                             "INSERT INTO directories (inode) VALUES (7); "
                             "INSERT INTO xattrs (inode, name, state, value) "
                             "VALUES (7, x'6b', 'absent', NULL); "
                             "INSERT INTO dirty (inode, seq) VALUES (7, 1); "
                             "UPDATE cache_state SET clean_shutdown = 0;"),
              IsOk());
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE cache_state SET schema_version = ",
                                    kTooOld)),
              IsOk());
  // chosen: another filesystem than TestRoot's: a btrfs whose root is the
  // top-level subvolume's root directory (BTRFS_FIRST_FREE_OBJECTID).
  constexpr uint8_t kOtherFill = 0xCD;
  constexpr uint64_t kBtrfsRootIno = 256;
  RootIdentity other = {.source = TestSource(kOtherFill),
                        .backing_ino = kBtrfsRootIno,
                        .backing_gen = 0,
                        .btime = std::nullopt};

  ASSERT_THAT(Migrate(db_, other), IsOk());

  EXPECT_THAT(GetSchemaVersion(db_), IsOkAndHolds(kSchemaVersion));
  EXPECT_THAT(GetSourceIdentity(db_), IsOkAndHolds(other.source));
  EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(true));
  // A fresh database: the start syncs the backing once.
  EXPECT_THAT(GetSyncOwed(db_), IsOkAndHolds(true));
  EXPECT_THAT(
      CountRows(db_, absl::StrCat("inodes WHERE id = 1 AND backing_ino = ",
                                  kBtrfsRootIno)),
      IsOkAndHolds(1));
  EXPECT_THAT(CountRows(db_, "inodes"), IsOkAndHolds(1));
  EXPECT_THAT(CountRows(db_, "dentries"), IsOkAndHolds(0));
  EXPECT_THAT(CountRows(db_, "directories"), IsOkAndHolds(1));
  EXPECT_THAT(CountRows(db_, "xattrs"), IsOkAndHolds(0));
  EXPECT_THAT(CountRows(db_, "dirty"), IsOkAndHolds(0));
}

TEST_F(MigrateTest, OlderThanV1FailsPrecondition) {
  RootIdentity root = TestRoot();
  ASSERT_THAT(Migrate(db_, root), IsOk());
  ASSERT_THAT(DowngradeToV1(db_, root.source), IsOk());
  ASSERT_THAT(
      db_.Exec("UPDATE meta SET value = '0' WHERE key = 'schema_version'"),
      IsOk());
  EXPECT_THAT(Migrate(db_, root),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  // The failed upgrade rolled back: nothing changed.
  EXPECT_THAT(CountRows(db_,
                        "meta WHERE key = 'schema_version' AND "
                        "value = '0'"),
              IsOkAndHolds(1));
  EXPECT_THAT(CountRows(db_, "sqlite_master WHERE name = 'cache_state'"),
              IsOkAndHolds(0));
}

TEST_F(MigrateTest, AV1VersionThatIsNotANumberIsCorrupt) {
  RootIdentity root = TestRoot();
  ASSERT_THAT(Migrate(db_, root), IsOk());
  ASSERT_THAT(DowngradeToV1(db_, root.source), IsOk());
  ASSERT_THAT(db_.Exec("UPDATE meta SET value = 'two' WHERE key = "
                       "'schema_version'"),
              IsOk());
  EXPECT_THAT(
      Migrate(db_, root),
      StatusIs(absl::StatusCode::kFailedPrecondition,
               HasSubstr("meta.schema_version is not an integer: 'two'")));
}

TEST_F(MigrateTest, DuplicateBackingIdentityViolatesUniqueConstraint) {
  RootIdentity root = TestRoot();
  ASSERT_THAT(Migrate(db_, root), IsOk());

  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * stmt,
      db_.Prepared("INSERT INTO inodes "
                   "(id, backing_ino, backing_gen, fuse_gen, attrs_valid) "
                   "VALUES (2, ?, ?, 1, 0)"));
  ASSERT_THAT(stmt->Bind(1, root.backing_ino), IsOk());
  ASSERT_THAT(stmt->Bind(2, root.backing_gen), IsOk());

  absl::StatusOr<bool> result = stmt->Step();
  ASSERT_FALSE(result.ok());
  EXPECT_EQ(result.status().code(), absl::StatusCode::kAlreadyExists);
}

// What hangs from an inode's row goes with it, by foreign keys alone: its
// listing's state, names, xattrs, symlink target, stubs and hold. A name that
// led to it stays, unknown, never a negative ("absent") entry (audit F8), and
// so does its dirty row, which only a sync point may take (schema.sql's
// `dirty`). The root's rows are untouched. (Of one kind each, for one row,
// whether or not an object can have them all.)
TEST_F(MigrateTest, DeletingAnInodeTakesWhatHangsFromItAndLeavesItsName) {
  ASSERT_THAT(Migrate(db_, TestRoot()), IsOk());
  ASSERT_THAT(
      db_.ExecScript(
          "INSERT INTO inodes (id, backing_ino, backing_gen, fuse_gen) "
          "VALUES (2, 99, 0, 1); "
          "INSERT INTO dentries (parent, name, state, inode) VALUES (1, x'63', "
          "'present', 2), "
          "(2, x'6e', 'absent', NULL), (2, x'73', 'refused', NULL); "
          "INSERT INTO directories (inode) VALUES (2); "
          "INSERT INTO xattrs (inode, name, state, value) "
          "VALUES (2, x'6b', 'present', x'76'); "
          "INSERT INTO symlinks VALUES (2, x'74'); "
          "INSERT INTO subvolumes VALUES (2, x'73', -5, 7, 16877, 2, 0, 0, 0, "
          "0, 0, 4096, 0, 0, 0, 0, 0, 0, 0, 0); "
          "INSERT INTO held_inodes (inode, copied) VALUES (2, 0); "
          "INSERT INTO dirty (inode, seq) VALUES (2, 1);"),
      IsOk());

  ASSERT_THAT(db_.Exec("DELETE FROM inodes WHERE id = 2"), IsOk());

  for (std::string_view gone :
       {"directories WHERE inode = 2", "dentries WHERE parent = 2",
        "xattrs WHERE inode = 2", "symlinks WHERE inode = 2",
        "subvolumes WHERE parent = 2", "held_inodes WHERE inode = 2"}) {
    EXPECT_THAT(CountRows(db_, gone), IsOkAndHolds(0)) << gone;
  }
  for (std::string_view left :
       {"dentries WHERE parent = 1 AND name = x'63' AND state = 'unknown' AND "
        "inode IS NULL",
        "dirty WHERE inode = 2", "inodes WHERE id = 1",
        "directories WHERE inode = 1"}) {
    EXPECT_THAT(CountRows(db_, left), IsOkAndHolds(1)) << left;
  }
}

TEST_F(MigrateTest, DentriesHaveAUsableRowid) {
  RootIdentity root = TestRoot();
  ASSERT_THAT(Migrate(db_, root), IsOk());

  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * insert_a,
      db_.Prepared("INSERT INTO dentries (parent, name, state, inode) "
                   "VALUES (1, ?, 'absent', NULL)"));
  ASSERT_THAT(insert_a->Bind(1, BlobOf("a")), IsOk());
  ASSERT_THAT(insert_a->ExecuteOnce(), IsOk());

  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * insert_b,
      db_.Prepared("INSERT INTO dentries (parent, name, state, inode) "
                   "VALUES (1, ?, 'absent', NULL)"));
  ASSERT_THAT(insert_b->Bind(1, BlobOf("b")), IsOk());
  ASSERT_THAT(insert_b->ExecuteOnce(), IsOk());

  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * select,
      db_.Prepared("SELECT rowid FROM dentries ORDER BY rowid"));
  std::vector<int64_t> rowids;
  ASSERT_THAT(select->ForEachRow([&](sqlite3::Statement &s) -> absl::Status {
    rowids.push_back(s.Column<int64_t>(0));
    return absl::OkStatus();
  }),
              IsOk());
  ASSERT_EQ(rowids.size(), 2u);
  EXPECT_LT(rowids[0], rowids[1]);
}

// Regression test for the typed cache_state table replacing the untyped
// key/value meta table, both in a fresh cache and after the v1 -> v2
// upgrade. Raw SQL only (no accessors), so it runs unchanged against the
// code from before the change, where it fails.
TEST_F(MigrateTest, CacheStateIsTypedAndMetaIsGone) {
  RootIdentity root = TestRoot();
  ASSERT_THAT(Migrate(db_, root), IsOk());
  EXPECT_THAT(CountRows(db_,
                        "sqlite_master WHERE type = 'table' AND "
                        "name = 'cache_state'"),
              IsOkAndHolds(1));
  EXPECT_THAT(CountRows(db_, "sqlite_master WHERE name = 'meta'"),
              IsOkAndHolds(0));

  // A v1 database, as v1 wrote it: every meta value bound as TEXT, and no
  // dentries.refused column (amendment 12, step 4.8; dropped here since
  // this starts from a fresh, current-schema database, which already has
  // it).
  ASSERT_THAT(
      db_.ExecScript(
          "DROP TRIGGER inodes_deleted_dirty; "
          "DROP TRIGGER inodes_inserted_dirty; "
          "DROP TABLE IF EXISTS dirty; "
          "DROP TRIGGER subvolumes_dropped; "
          "DROP TABLE IF EXISTS cache_state; "
          "DROP TABLE IF EXISTS meta; "
          "DROP TRIGGER inodes_delete_unknowns; "
          "CREATE TABLE dentries_v1 (parent INTEGER NOT NULL REFERENCES "
          "inodes (id) ON DELETE CASCADE, name BLOB NOT NULL, inode INTEGER "
          "NULL REFERENCES inodes (id) ON DELETE SET NULL, "
          "PRIMARY KEY (parent, name)) STRICT; "
          "INSERT INTO dentries_v1 SELECT parent, name, inode FROM dentries; "
          "DROP TABLE dentries; "
          "ALTER TABLE dentries_v1 RENAME TO dentries; "
          "CREATE INDEX dentries_inode ON dentries (inode); "
          "ALTER TABLE directories DROP COLUMN epoch; "
          "CREATE TABLE meta (key TEXT PRIMARY KEY, value ANY) STRICT; "
          "INSERT INTO meta VALUES ('schema_version', '1'), "
          "('gen_counter', '12345');"),
      IsOk());
  std::string device_bytes = root.source.Serialize();
  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * insert,
      db_.Prepared("INSERT INTO meta VALUES ('source_device_id', ?)"));
  ASSERT_THAT(insert->Bind(1, std::string_view(device_bytes)), IsOk());
  ASSERT_THAT(insert->ExecuteOnce(), IsOk());

  ASSERT_THAT(Migrate(db_, root), IsOk());
  EXPECT_THAT(CountRows(db_, "sqlite_master WHERE name = 'meta'"),
              IsOkAndHolds(0));
  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * state,
      db_.Prepared("SELECT schema_version, typeof(source_identity), "
                   "source_identity, clean_shutdown FROM cache_state"));
  ASSERT_THAT(state->Step(), IsOkAndHolds(true));
  EXPECT_EQ(state->Column<int>(0), kSchemaVersion);
  EXPECT_EQ(state->Column<std::string>(1), "blob");
  std::vector<uint8_t> stored = state->Column<std::vector<uint8_t>>(2);
  EXPECT_EQ(std::string(stored.begin(), stored.end()), device_bytes);
  EXPECT_EQ(state->Column<int>(3), 1);
  ASSERT_THAT(state->Step(), IsOkAndHolds(false));

  // The upgraded dentries table has the readdir indexes a fresh one has
  // (Phase 6.2: schema.sql, "dentries_present").
  EXPECT_THAT(CountRows(db_,
                        "sqlite_master WHERE type = 'index' AND name IN "
                        "('dentries_present', 'dentries_unknown')"),
              IsOkAndHolds(2));
}

// A database that answers nothing says neither what schema it has nor what
// mounts it records: each question is an error, never "none".
TEST_F(MigrateTest, ADatabaseThatCannotBeAskedIsAnError) {
  ASSERT_THAT(Migrate(db_, TestRoot()), IsOk());
  // Every statement is interrupted (SQLITE_INTERRUPT, no storage failure).
  sqlite3_progress_handler(db_.Get(), 1, [](void *) { return 1; }, nullptr);
  EXPECT_THAT(Migrate(db_, TestRoot()), Not(IsOk()));
  EXPECT_THAT(HeldMountsOfThisBoot(db_), Not(IsOk()));
  EXPECT_THAT(LiveDeadConnections(db_, FileDescriptor()), Not(IsOk()));
  EXPECT_THAT(
      RefuseColdStartOverLiveMount(db_, "cache.db", FileDescriptor(), "is old"),
      AllOf(Not(IsOk()),
            StatusIs(testing::_, Not(HasSubstr("delete the database")))));
  sqlite3_progress_handler(db_.Get(), 0, nullptr, nullptr);
}

// What is damage: SQLite's word, what is not there, and dcfs's own checks.
TEST_F(MigrateTest, WhatSaysThatACacheIsDamaged) {
  for (int code : {SQLITE_CORRUPT, SQLITE_NOTADB, SQLITE_ERROR}) {
    EXPECT_TRUE(SaysDamage(sqlite3::Sqlite3ErrorCodeToStatus(code))) << code;
  }
  EXPECT_TRUE(SaysDamage(absl::FailedPreconditionError("no cache_state row")));
  EXPECT_TRUE(SaysDamage(absl::InvalidArgumentError("out of range")));
  for (int code : {SQLITE_BUSY, SQLITE_NOMEM, SQLITE_RANGE}) {
    EXPECT_FALSE(SaysDamage(sqlite3::Sqlite3ErrorCodeToStatus(code))) << code;
  }
  EXPECT_FALSE(SaysDamage(absl::NotFoundError("no boot id")));
}

// A record of the earlier mounts that is damaged is cured by a deletion; one
// that a disk may not have read is not.
TEST_F(MigrateTest, OnlyADamagedRecordOfMountsIsAdvisedToBeDeleted) {
  ASSERT_THAT(Migrate(db_, TestRoot()), IsOk());
  auto refused = [&] {
    return RefuseColdStartOverLiveMount(db_, "cache.db", FileDescriptor(),
                                        "is old");
  };
  EXPECT_THAT(refused(), IsOk());
  ASSERT_THAT(db_.ExecScript("PRAGMA ignore_check_constraints = ON;"
                             "INSERT INTO held_mounts VALUES (-1);"),
              IsOk());
  EXPECT_THAT(refused(), StatusIs(absl::StatusCode::kFailedPrecondition,
                                  HasSubstr("delete the database")));
  ASSERT_THAT(db_.ExecScript("PRAGMA writable_schema = ON;"
                             "UPDATE sqlite_schema SET rootpage = 99999 "
                             "WHERE name = 'held_mounts';"
                             "PRAGMA writable_schema = RESET;"),
              IsOk());
  absl::Status malformed = refused();
  EXPECT_TRUE(sqlite3::IsStorageFailure(malformed)) << malformed;
  EXPECT_THAT(malformed,
              StatusIs(testing::_, Not(HasSubstr("delete the database"))));
}

// Which versions a start replaces: the ones before this build's, no other, and
// only if it may. A cache_state with no version is an error.
TEST_F(MigrateTest, OnlyAKnownEarlierVersionIsReplacedAndOnlyIfItMayBe) {
  std::vector<std::string> asked;
  auto refuse = [&](std::string_view why) -> absl::Status {
    asked.emplace_back(why);
    return FailedPreconditionErrorBuilder() << "not now";
  };
  StartFacts facts = {.may_start_cold = refuse};
  EXPECT_THAT(Migrate(db_, TestRoot(), facts), IsOk()) << "no cache";
  for (int version : {0, 1, kTooOld, kSchemaVersion, kSchemaVersion + 1}) {
    asked.clear();
    ASSERT_THAT(db_.Exec(absl::StrCat(
                    "UPDATE cache_state SET schema_version = ", version)),
                IsOk());
    bool older = version >= 1 && version < kSchemaVersion;
    EXPECT_EQ(Migrate(db_, TestRoot(), facts).ok(), version == kSchemaVersion)
        << version;
    EXPECT_EQ(asked.size(), older ? 1u : 0u) << version;
    EXPECT_THAT(GetSchemaVersion(db_), IsOkAndHolds(version)) << "untouched";
  }
  ASSERT_THAT(db_.Exec("ALTER TABLE cache_state DROP COLUMN schema_version"),
              IsOk());
  EXPECT_THAT(Migrate(db_, TestRoot(), facts),
              StatusIs(absl::StatusCode::kInternal));
}

// A cold start that cannot take the old cache's tables away keeps it: here one
// is of a module that is not there.
TEST_F(MigrateTest, AnOlderCacheThatCannotBeDroppedIsKept) {
  ASSERT_THAT(Migrate(db_, TestRoot()), IsOk());
  ASSERT_THAT(
      db_.ExecScript("UPDATE cache_state SET schema_version = 1;"
                     "PRAGMA writable_schema = ON;"
                     "INSERT INTO sqlite_schema VALUES ('table', 'odd', 'odd',"
                     " 0, 'CREATE VIRTUAL TABLE odd USING no_such_module');"
                     "PRAGMA writable_schema = RESET"),
      IsOk());
  EXPECT_THAT(Migrate(db_, TestRoot()), Not(IsOk()));
  EXPECT_THAT(GetSchemaVersion(db_), IsOkAndHolds(1));
  EXPECT_THAT(CountRows(db_, "inodes"), IsOkAndHolds(1));
}

TEST_F(MigrateTest, ACacheOfAnotherFilesystemIsRefused) {
  ASSERT_THAT(Migrate(db_, TestRoot()), IsOk());
  constexpr uint8_t kOtherFill = 0xCD;
  for (const SourceIdentity &other :
       {TestSource(kOtherFill),
        SourceIdentity{.kind = SourceIdentity::Kind::kNfs}}) {
    RootIdentity root = TestRoot();
    root.source = other;
    EXPECT_THAT(Migrate(db_, root),
                StatusIs(absl::StatusCode::kFailedPrecondition,
                         AllOf(HasSubstr(absl::StrCat(
                                   "created for filesystem ",
                                   TestRoot().source.ToString(),
                                   ", but SOURCE is on ", other.ToString())),
                               HasSubstr("delete the database"))));
  }
}

// On NFS the root says little (two servers' exports with one fsid= number have
// equal ones), so a start also needs an object that is as the cache has it
// (formal/ident.tla, Proven; known_bugs/ident_net_root_alone_proves). The cache
// here is as an orderly stop leaves it, and each start is over another mount.
class NfsProofTest : public MigrateTest {
 protected:
  void SetUp() override {
    MigrateTest::SetUp();
    root_.source = {.kind = SourceIdentity::Kind::kNfs};
    root_.handle = {.handle_type = 1, .bytes = {1}};
    root_.ctime = absl::FromUnixSeconds(kRootChange);
    ASSERT_THAT(Migrate(db_, root_), IsOk());
    ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
    ASSERT_THAT(SetMountId(db_, kMount), IsOk());
    Sql(
        absl::StrCat("UPDATE inodes SET attrs_valid = 1, ctime_ns = 0, "
                     "ctime_s = ",
                     kRootChange, " WHERE id = 1"));
  }

  void Sql(const std::string &sql) {
    ASSERT_THAT(db_.ExecScript(sql), IsOk()) << sql;
  }

  // The inode number of the `n`th object that AddRows adds.
  static uint64_t Ino(int n) { return kFirstIno + static_cast<uint64_t>(n); }

  // Rows of `count` objects, each with its inode number for a change time.
  void AddRows(int count) {
    Sql(absl::StrCat(
        "WITH RECURSIVE n(i) AS (SELECT ", Ino(0),
        " UNION ALL SELECT i + 1 FROM n WHERE i < ", Ino(count - 1),
        ") "
        "INSERT INTO inodes (backing_ino, backing_gen, fuse_gen, handle_type, "
        "handle, attrs_valid, ctime_s, ctime_ns) "
        "SELECT i, 0, 7, 1, x'02', 1, i, 0 FROM n"));
  }

  // A start over SOURCE as `root` has its root and with the objects `there`
  // unchanged on it, and any other as `otherwise_`. `asked_` is then what it
  // asked about.
  absl::Status Start(const RootIdentity &root, std::vector<uint64_t> there = {},
                     std::string boot = "another boot",
                     uint64_t mount_id = kMount) {
    asked_.clear();
    auto look_at =
        [&asked = asked_, &answer = answer_, &there, &otherwise = otherwise_](
            const CachedObject &object) -> absl::StatusOr<ObjectNow> {
      asked.push_back(object.ino);
      EXPECT_EQ(object.handle, (FileHandle{.handle_type = 1, .bytes = {2}}));
      EXPECT_EQ(object.ctime,
                absl::FromUnixSeconds(static_cast<int64_t>(object.ino)));
      RETURN_IF_ERROR(answer);
      return absl::c_linear_search(there, object.ino) ? ObjectNow::kUnchanged
                                                      : otherwise;
    };
    return Migrate(
        db_, root,
        {.boot_id = std::move(boot), .mount_id = mount_id, .look_at = look_at});
  }

  // As a start that doubts every owner leaves it; and the root is dirty, so
  // that it is no proof either.
  void ForgetEveryRow() {
    Sql("UPDATE inodes SET attrs_valid = 0;"
        "INSERT INTO dirty (inode, seq) VALUES (1, 1)");
  }

  // SOURCE's root as another server's: the same in all but its change time.
  RootIdentity Elsewhere() const {
    RootIdentity root = root_;
    root.ctime = absl::FromUnixSeconds(kRootChange + 1);
    return root;
  }

  static constexpr uint64_t kFirstIno = 10;
  static constexpr int64_t kRootChange = 1'700'000'000;
  static constexpr uint64_t kMount = 77;
  RootIdentity root_ = TestRoot();
  std::vector<uint64_t> asked_;
  ObjectNow otherwise_ = ObjectNow::kChanged;
  absl::Status answer_ = absl::OkStatus();
};

// The usual start costs the server nothing more.
TEST_F(NfsProofTest, TheRootsOwnChangeTimeIsEnough) {
  AddRows(1);
  Sql("INSERT INTO dirty (inode, seq) VALUES (1, 1)");
  EXPECT_THAT(Start(root_), IsOk());
  EXPECT_THAT(asked_, IsEmpty());
  EXPECT_THAT(CountRows(db_, "inodes"), IsOkAndHolds(2)) << "kept";
}

TEST_F(NfsProofTest, ARowThatIsAsItWasIsEnough) {
  constexpr int kRows = 3;
  AddRows(kRows);
  EXPECT_THAT(Start(Elsewhere(), {Ino(1), Ino(2)}), IsOk());
  EXPECT_THAT(asked_, ElementsAre(Ino(0), Ino(1)))
      << "the first that is ends it";
  EXPECT_THAT(CountRows(db_, "inodes"), IsOkAndHolds(kRows + 1)) << "kept";
}

// Another server's: refused, after a bounded number of questions, and left as
// it was.
TEST_F(NfsProofTest, ACacheOfWhichNothingIsAsItWasIsRefused) {
  AddRows(kMaxRowsToTry + 1);
  EXPECT_THAT(Start(Elsewhere(), {Ino(kMaxRowsToTry)}),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       AllOf(HasSubstr("another NFS server or export"),
                             HasSubstr("delete the database"))));
  EXPECT_THAT(asked_, SizeIs(kMaxRowsToTry));
  EXPECT_THAT(CountRows(db_, "inodes"), IsOkAndHolds(kMaxRowsToTry + 2));
  // Nor is any by the default, which is for a source with a UUID.
  EXPECT_THAT(Migrate(db_, Elsewhere()),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  // So with no row to ask about, by the root alone.
  Sql("DELETE FROM inodes WHERE id > 1");
  EXPECT_THAT(Start(Elsewhere()),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

// ESTALE from every object asked about does not say whose cache it is: the
// server may only be starting. The start says so, unless something has shown
// another change time.
TEST_F(NfsProofTest, AServerThatOpensNothingIsNotCalledAnother) {
  constexpr int kRows = 2;
  AddRows(kRows);
  otherwise_ = ObjectNow::kNoAnswer;
  EXPECT_THAT(Start(Elsewhere()).ToString(),
              HasSubstr("another NFS server or export"))
      << "the root, whose row is current, has another";
  Sql("INSERT INTO dirty (inode, seq) VALUES (1, 1)");
  EXPECT_THAT(Start(Elsewhere()),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       AllOf(HasSubstr("says nothing of the 2 objects"),
                             HasSubstr("start again"),
                             Not(HasSubstr("was created for another")))));
  EXPECT_THAT(CountRows(db_, "inodes"), IsOkAndHolds(kRows + 1)) << "kept";
  otherwise_ = ObjectNow::kChanged;
  EXPECT_THAT(Start(Elsewhere()).ToString(),
              HasSubstr("another NFS server or export"));
}

// A filesystem without a change time for an object makes up 0, on every
// instance: it proves nothing, and is no sign of another.
TEST_F(NfsProofTest, AChangeTimeOfZeroProvesNothing) {
  constexpr int kRows = 2;
  AddRows(kRows);
  Sql(
      absl::StrCat("UPDATE inodes SET ctime_s = 0 WHERE id = 1 OR "
                   "backing_ino = ",
                   Ino(0)));
  root_.ctime = std::nullopt;
  otherwise_ = ObjectNow::kNoAnswer;
  EXPECT_THAT(Start(root_).ToString(), HasSubstr("says nothing of the 1 "));
  EXPECT_THAT(asked_, ElementsAre(Ino(1)));
  // Nor is it a sign when only SOURCE has none: a FAT root that dcfs changed,
  // mounted again on the server.
  Sql(absl::StrCat("UPDATE inodes SET ctime_s = ", kRootChange,
                   " WHERE id = 1"));
  EXPECT_THAT(Start(root_).ToString(), HasSubstr("says nothing of the 1 "));
}

// Not asked about: a dirty row, whose object may have changed after it was last
// durable, and one with unknown attributes (a file open for writing or mapped).
TEST_F(NfsProofTest, OnlyKnownRowsThatAreNotDirtyAreAskedAbout) {
  constexpr int kRows = 3;
  AddRows(kRows);
  Sql(
      absl::StrCat("INSERT INTO dirty (inode, seq) SELECT id, 1 FROM inodes "
                   "WHERE backing_ino = ",
                   Ino(0),
                   "; UPDATE inodes SET attrs_valid = 0 "
                   "WHERE backing_ino = ",
                   Ino(1)));
  EXPECT_THAT(Start(Elsewhere(), {Ino(0), Ino(1), Ino(2)}), IsOk());
  EXPECT_THAT(asked_, ElementsAre(Ino(2)));
}

// A start that doubts every owner leaves no row known (ForgetEveryOwner), and
// the objects are where they were: one that is as its row has it still shows
// whose the cache is.
// No proof: it is which rows a statement finds. Tried: //tools/sqlite_proof has
// what a start makes of an error, over a database without such rows.
TEST_F(NfsProofTest, AnUnknownRowThatIsAsItWasIsEnoughWhereNoneIsKnown) {
  constexpr int kRows = 2;
  AddRows(kRows);
  ForgetEveryRow();
  EXPECT_THAT(Start(Elsewhere(), {Ino(1)}), IsOk());
  EXPECT_THAT(asked_, ElementsAre(Ino(0), Ino(1)));
  EXPECT_THAT(CountRows(db_, "inodes"), IsOkAndHolds(kRows + 1)) << "kept";
}

// A cold cache in its place would end every NFS handle, and the server may only
// be starting.
// No proof: as the case above.
// Tried: the same.
TEST_F(NfsProofTest, AServerSilentOnUnknownRowsRefusesTheStart) {
  constexpr int kRows = 2;
  AddRows(kRows);
  ForgetEveryRow();
  otherwise_ = ObjectNow::kNoAnswer;
  EXPECT_THAT(Start(Elsewhere()),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       AllOf(HasSubstr("says nothing of the 2 objects"),
                             HasSubstr("start again"))));
  EXPECT_THAT(CountRows(db_, "inodes"), IsOkAndHolds(kRows + 1)) << "kept";
}

// A changed object may be why its row is unknown, so it does not show the cache
// to be another source's.
// No proof: as the case above.
// Tried: the same.
TEST_F(NfsProofTest, AChangedObjectOfAnUnknownRowIsNoSignOfAnotherSource) {
  AddRows(2);
  ForgetEveryRow();
  EXPECT_THAT(Start(Elsewhere()), IsOk());
  EXPECT_THAT(asked_, ElementsAre(Ino(0), Ino(1)));
  EXPECT_THAT(CountRows(db_, "inodes"), IsOkAndHolds(1)) << "cold";
}

// A row that is damaged is no proof and no reason to ask the next.
TEST_F(NfsProofTest, ADamagedRowIsADamagedDatabase) {
  AddRows(1);
  Sql("UPDATE inodes SET handle_type = 1 << 40 WHERE id > 1");
  auto damaged = StatusIs(absl::StatusCode::kFailedPrecondition,
                          HasSubstr("is damaged, or not dcfs's"));
  EXPECT_THAT(Start(Elsewhere(), {Ino(0)}), damaged);
  EXPECT_THAT(asked_, IsEmpty());
  ForgetEveryRow();
  EXPECT_THAT(Start(Elsewhere(), {Ino(0)}), damaged);
  EXPECT_THAT(asked_, IsEmpty());
}

// A server that cannot be asked says nothing of the cache.
TEST_F(NfsProofTest, AnObjectThatCannotBeAskedAboutFailsTheStart) {
  AddRows(1);
  answer_ = ErrnoToStatus(EIO, "the server is away");
  EXPECT_THAT(Start(Elsewhere()), StatusIs(testing::_, HasSubstr("is away")));
  EXPECT_THAT(CountRows(db_, "inodes"), IsOkAndHolds(2)) << "kept";
}

// The last start's own mount is the same source, whatever the rows say.
TEST_F(NfsProofTest, TheSameMountOnTheSameBootNeedsNoProof) {
  AddRows(1);
  Sql("INSERT INTO dirty (inode, seq) SELECT id, 1 FROM inodes");
  EXPECT_THAT(Start(Elsewhere(), {}, "boot"), IsOk());
  EXPECT_THAT(CountRows(db_, "inodes"), IsOkAndHolds(2)) << "kept";
  EXPECT_THAT(asked_, IsEmpty());
  EXPECT_THAT(Start(Elsewhere(), {}, "boot", kMount + 1), IsOk());
  EXPECT_THAT(CountRows(db_, "inodes"), IsOkAndHolds(1)) << "cold";
}

// With nothing to compare (the root dirty or its attributes unknown, and no
// other row with a change time) nothing cached is known to be right: a cold
// cache in its place, unless it may not be replaced
// (known_bugs/ident_net_unproven_kept).
TEST_F(NfsProofTest, ACacheWithNothingToCompareStartsCold) {
  for (std::string_view unknown :
       {"INSERT INTO dirty (inode, seq) VALUES (1, 1)",
        "UPDATE inodes SET attrs_valid = 0"}) {
    SCOPED_TRACE(unknown);
    ASSERT_THAT(SetSyncOwed(db_, false), IsOk());
    AddRows(1);
    Sql(absl::StrCat(unknown,
                     "; UPDATE inodes SET attrs_valid = 0, ctime_s = 0 "
                     "WHERE id > 1"));
    auto refuse = [](std::string_view why) -> absl::Status {
      return FailedPreconditionErrorBuilder() << why;
    };
    EXPECT_THAT(Migrate(db_, Elsewhere(), {.may_start_cold = refuse}),
                StatusIs(absl::StatusCode::kFailedPrecondition,
                         HasSubstr("holds nothing that shows")));
    EXPECT_THAT(CountRows(db_, "inodes"), IsOkAndHolds(2)) << "kept";
    // By the defaults no object is as it was, and a cold start is fine.
    EXPECT_THAT(Migrate(db_, Elsewhere()), IsOk());
    EXPECT_THAT(CountRows(db_, "inodes"), IsOkAndHolds(1)) << "cold";
    EXPECT_THAT(GetSyncOwed(db_), IsOkAndHolds(true));
  }
}

// What a start has to know of removed files is nowhere else, so a cold cache
// keeps the tables of it, and no other row.
TEST_F(NfsProofTest, AColdCacheKeepsTheNotesOfHiddenNames) {
  Sql("UPDATE inodes SET attrs_valid = 0;"
      "INSERT INTO held_mounts VALUES (1);"
      "INSERT INTO hidden_name_key VALUES (1, x'07');"
      "INSERT INTO noted_directories VALUES (1, 1, x'02', 'boot', 1);"
      "INSERT INTO taken_name VALUES (1, 1, x'02', x'03', x'04');"
      "INSERT INTO late_objects VALUES (1, x'02', 1, 1, 'boot')");
  ASSERT_THAT(Migrate(db_, Elsewhere()), IsOk());
  EXPECT_THAT(CountRows(db_, "held_mounts"), IsOkAndHolds(0)) << "cold";
  for (std::string_view table : kTablesOfNotes) {
    EXPECT_THAT(CountRows(db_, table), IsOkAndHolds(1)) << table;
  }
}

// Nor does it lose what a killed run was changing, which the server may do yet:
// a change of the root, which is unknown for it, and of no other.
TEST_F(NfsProofTest, AColdCacheNotesWhatTheLastRunWasChanging) {
  for (bool killed : {false, true}) {
    AddRows(1);
    Sql(
        absl::StrCat("UPDATE inodes SET attrs_valid = 0 WHERE id = 1;"
                     "INSERT INTO dirty (inode, reason, seq) "
                     "SELECT id, 'mutation', 1 FROM inodes;"
                     "UPDATE cache_state SET boot_id = 'boot', "
                     "clean_shutdown = ",
                     killed ? 0 : 1));
    ASSERT_THAT(Migrate(db_, Elsewhere()), IsOk());
    ASSERT_THAT(CountRows(db_, "inodes"), IsOkAndHolds(1)) << "cold";
    EXPECT_THAT(CountRows(db_, "late_objects"), IsOkAndHolds(killed ? 1 : 0));
  }
  EXPECT_THAT(CountRows(db_,
                        "late_objects WHERE changed = 1 "
                        "AND boot_id = 'boot'"),
              IsOkAndHolds(1));
}

// The start's look forgets the connections that are gone, and is an error if
// it cannot. A directory stands in for fusectl (bedrock/fusectl.h).
TEST_F(MigrateTest, LiveDeadConnectionsForgetsTheGoneOnes) {
  ASSERT_THAT(Migrate(db_, TestRoot()), IsOk());
  ASSERT_THAT(db_.Exec("INSERT INTO held_mounts VALUES (7), (8)"), IsOk());
  std::string dir = absl::StrCat(::testing::TempDir(), "stand_in_fusectl");
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), dir, 0700), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), dir + "/8", 0700), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor fusectl,
                       BackingOpenat(DirFd::Cwd(), dir, O_PATH | O_DIRECTORY));

  ASSERT_THAT(db_.Exec("CREATE TRIGGER keep BEFORE DELETE ON held_mounts "
                       "BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  EXPECT_THAT(LiveDeadConnections(db_, fusectl), Not(IsOk()));
  ASSERT_THAT(db_.Exec("DROP TRIGGER keep"), IsOk());

  EXPECT_THAT(LiveDeadConnections(db_, fusectl),
              IsOkAndHolds(ElementsAre(Field(&DeadConnection::number, 8))));
  EXPECT_THAT(ListHeldMounts(db_), IsOkAndHolds(ElementsAre(8)));
}

// No boot id to compare with is no evidence that the mounts are another
// boot's: an error, not "none".
TEST_F(MigrateTest, HeldMountsNeedThisBootsId) {
  ASSERT_THAT(Migrate(db_, TestRoot()), IsOk());
  constexpr char kDir[] = "/proc/sys/kernel/random";
  ASSERT_THAT(BackingMount("tmpfs", kDir, "tmpfs", 0, nullptr), IsOk());
  EXPECT_THAT(HeldMountsOfThisBoot(db_), StatusIs(absl::StatusCode::kNotFound));
  ASSERT_THAT(BackingUmount2(kDir, 0), IsOk());
  EXPECT_THAT(HeldMountsOfThisBoot(db_), IsOkAndHolds(IsEmpty()));
}

}  // namespace
}  // namespace dcfs
