// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/migrate.h"

#include <fcntl.h>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/device_id.h"
#include "dcfs/fd.h"
#include "dcfs/fusectl.h"
#include "dcfs/held_mounts.h"
#include "dcfs/ret_check.h"
#include "dcfs/sqlite.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "sqlite3.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Ne;
using ::testing::Not;

// Views the bytes of `s` as a blob for Statement::Bind() -- see the
// AsBlob() comment in migrate.cc. Several schema columns exercised directly
// by these tests (dentries.name, xattrs.name/value, symlinks.target) are
// BLOB in a STRICT table and reject a bound TEXT value outright.
std::span<const uint8_t> Blob(std::string_view s) {
  return {reinterpret_cast<const uint8_t *>(s.data()), s.size()};
}

DeviceId TestDeviceId(uint8_t fill) {
  DeviceId id;
  id.uuid.fill(fill);
  return id;
}

RootIdentity TestRoot() {
  return RootIdentity{.device_id = TestDeviceId(0xAB),
                      .fstype = 0xEF53,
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

  ASSERT_OK_AND_ASSIGN(DeviceId source, GetSourceDeviceId(db_));
  EXPECT_EQ(source, root.device_id);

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
  EXPECT_THAT(CountRows(db_, "filesystems WHERE parent_inode IS NULL"),
              IsOkAndHolds(1));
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
    ASSERT_THAT(
        last_run.Exec(absl::StrCat("UPDATE cache_state SET schema_version = ",
                                   kSchemaVersion - 1)),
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

  ASSERT_OK_AND_ASSIGN(DeviceId device_before, GetSourceDeviceId(db_));
  ASSERT_OK_AND_ASSIGN(int64_t inodes_before, CountRows(db_, "inodes"));
  ASSERT_OK_AND_ASSIGN(int64_t fs_before, CountRows(db_, "filesystems"));
  ASSERT_OK_AND_ASSIGN(int64_t dirs_before, CountRows(db_, "directories"));

  ASSERT_THAT(Migrate(db_, root), IsOk());

  EXPECT_THAT(GetSourceDeviceId(db_), IsOkAndHolds(device_before));
  EXPECT_THAT(CountRows(db_, "inodes"), IsOkAndHolds(inodes_before));
  EXPECT_THAT(CountRows(db_, "filesystems"), IsOkAndHolds(fs_before));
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
  add("61", -9223372036854775807 - 1);
  add("62", -9223372036854775807);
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
  add("65", -9223372036854775807 + 3);
  ASSERT_THAT(db_.Exec("UPDATE dentries SET state = 'unknown' "
                       "WHERE name = x'65'"),
              IsOk());
  ASSERT_THAT(db_.Exec("DELETE FROM dentries WHERE name = x'65'"), IsOk());
  EXPECT_THAT(CountRows(db_, "subvolumes"), IsOkAndHolds(0));
  // A refused dentry staying refused keeps its row.
  add("63", -9223372036854775807 + 1);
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

TEST_F(MigrateTest, WrongSchemaVersionFailsPrecondition) {
  RootIdentity root = TestRoot();
  ASSERT_THAT(Migrate(db_, root), IsOk());
  ASSERT_THAT(db_.Exec("UPDATE cache_state SET schema_version = 99"), IsOk());

  EXPECT_THAT(Migrate(db_, root),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

TEST_F(MigrateTest, MissingRootInodeFailsPreconditionAsCorrupt) {
  RootIdentity root = TestRoot();
  ASSERT_THAT(Migrate(db_, root), IsOk());
  ASSERT_THAT(db_.Exec("DELETE FROM inodes WHERE id = 1"), IsOk());

  EXPECT_THAT(Migrate(db_, root),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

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
                        "source_device_id, clean_shutdown) "
                        "VALUES (2, 2, x'00', 1)")
                   .ok());
  // And typed: STRICT rejects a TEXT device id.
  EXPECT_FALSE(
      db_.Exec("UPDATE cache_state SET source_device_id = 'text'").ok());
}

TEST_F(MigrateTest, MissingCacheStateRowIsCorrupt) {
  ASSERT_THAT(Migrate(db_, TestRoot()), IsOk());
  ASSERT_THAT(db_.Exec("DELETE FROM cache_state"), IsOk());
  EXPECT_THAT(GetSourceDeviceId(db_),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  EXPECT_THAT(SetCleanShutdown(db_, true), testing::Not(IsOk()));
}

// Turns a freshly created current-version database back into what schema
// v1 looked like, as far as any later migration step can tell: v1 kept
// cache-wide state in a key/value `meta` table, binding every value --
// including the device id's raw bytes -- as TEXT, and dentries had no
// `refused` column (amendment 12, step 4.8) -- dropped here since this
// starts from a fresh (current-schema) database, which already has it.
absl::Status DowngradeToV1(sqlite3::Connection &db, const DeviceId &device) {
  RETURN_IF_ERROR(db.ExecScript(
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

// A v1 cache starts fresh: dcfs keeps no migrations before it ships (russ,
// 2026-12-10, "We haven't shipped dcfs yet, so schema migrations are not yet
// necessary."). Its tables are gone and the new one holds only the root.
TEST_F(MigrateTest, AV1CacheStartsFresh) {
  RootIdentity root = TestRoot();
  ASSERT_THAT(Migrate(db_, root), IsOk());
  ASSERT_THAT(DowngradeToV1(db_, root.device_id), IsOk());
  std::string device_bytes = root.device_id.Serialize();
  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * insert,
      db_.Prepared("INSERT INTO inodes "
                   "(id, device_id, backing_ino, backing_gen, fuse_gen) "
                   "VALUES (7, ?, 70, 0, 12345)"));
  ASSERT_THAT(insert->Bind(1, Blob(device_bytes)), IsOk());
  ASSERT_THAT(insert->ExecuteOnce(), IsOk());

  ASSERT_THAT(Migrate(db_, root), IsOk());

  EXPECT_THAT(GetSchemaVersion(db_), IsOkAndHolds(kSchemaVersion));
  EXPECT_THAT(CountRows(db_, "sqlite_master WHERE name = 'meta'"),
              IsOkAndHolds(0));
  EXPECT_THAT(CountRows(db_, "inodes"), IsOkAndHolds(1));
  EXPECT_THAT(CountRows(db_, "inodes WHERE id = 1 AND fuse_gen = 0"),
              IsOkAndHolds(1));
  EXPECT_THAT(GetSourceDeviceId(db_), IsOkAndHolds(root.device_id));
  // v1 kept no clean-shutdown flag or dirty set: a sync is owed.
  EXPECT_THAT(GetSyncOwed(db_), IsOkAndHolds(true));
  ASSERT_THAT(Migrate(db_, root), IsOk());
  EXPECT_THAT(CountRows(db_, "inodes"), IsOkAndHolds(1));
}

// A root row that cannot be queried fails the start with SQLite's own error:
// only a value dcfs never writes is a damaged database's, to be deleted.
TEST_F(MigrateTest, ARootThatCannotBeQueriedIsAnError) {
  ASSERT_THAT(Migrate(db_, TestRoot()), IsOk());
  ASSERT_THAT(db_.Exec("ALTER TABLE inodes DROP COLUMN fuse_gen"), IsOk());
  EXPECT_THAT(Migrate(db_, TestRoot()),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("no such column: i.fuse_gen")));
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
  ASSERT_THAT(
      db_.Exec(absl::StrCat("UPDATE cache_state SET schema_version = ",
                            kSchemaVersion - 1, ", clean_shutdown = 1")),
      IsOk());
  ASSERT_THAT(Migrate(db_, TestRoot()), IsOk());
  EXPECT_THAT(GetSyncOwed(db_), IsOkAndHolds(true));
  // An older cache whose last run ended cleanly but holds a dirty row.
  ASSERT_THAT(SetSyncOwed(db_, false), IsOk());
  ASSERT_THAT(
      db_.Exec(absl::StrCat("UPDATE cache_state SET schema_version = ",
                            kSchemaVersion - 1, ", clean_shutdown = 1")),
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
                                    kSchemaVersion - 1)),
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
  std::string device_bytes = TestRoot().device_id.Serialize();
  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * insert,
      db_.Prepared("INSERT INTO inodes "
                   "(id, device_id, backing_ino, backing_gen, fuse_gen) "
                   "VALUES (7, ?, 70, 0, 12345)"));
  ASSERT_THAT(insert->Bind(1, Blob(device_bytes)), IsOk());
  ASSERT_THAT(insert->ExecuteOnce(), IsOk());
  ASSERT_THAT(
      db_.ExecScript("INSERT INTO dentries VALUES (1, x'64', 'present', 7); "
                     "INSERT INTO directories (inode) VALUES (7); "
                     "INSERT INTO xattrs (inode, name, state, value) "
                     "VALUES (7, x'6b', 'absent', NULL); "
                     "INSERT INTO dirty (inode, seq) VALUES (7, 1); "
                     "UPDATE cache_state SET clean_shutdown = 0;"),
      IsOk());
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE cache_state SET schema_version = ",
                                    kSchemaVersion - 1)),
              IsOk());
  // chosen: another filesystem than TestRoot's: a btrfs whose root is the
  // top-level subvolume's root directory (BTRFS_FIRST_FREE_OBJECTID).
  constexpr uint8_t kOtherFill = 0xCD;
  constexpr int64_t kBtrfsMagic = 0x9123683E;
  constexpr uint64_t kBtrfsRootIno = 256;
  RootIdentity other = {.device_id = TestDeviceId(kOtherFill),
                        .fstype = kBtrfsMagic,
                        .backing_ino = kBtrfsRootIno,
                        .backing_gen = 0,
                        .btime = std::nullopt};

  ASSERT_THAT(Migrate(db_, other), IsOk());

  EXPECT_THAT(GetSchemaVersion(db_), IsOkAndHolds(kSchemaVersion));
  EXPECT_THAT(GetSourceDeviceId(db_), IsOkAndHolds(other.device_id));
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
  EXPECT_THAT(CountRows(db_, "filesystems"), IsOkAndHolds(1));
}

TEST_F(MigrateTest, OlderThanV1FailsPrecondition) {
  RootIdentity root = TestRoot();
  ASSERT_THAT(Migrate(db_, root), IsOk());
  ASSERT_THAT(DowngradeToV1(db_, root.device_id), IsOk());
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
  ASSERT_THAT(DowngradeToV1(db_, root.device_id), IsOk());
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
  std::string device_bytes = root.device_id.Serialize();

  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * stmt,
      db_.Prepared(
          "INSERT INTO inodes "
          "(id, device_id, backing_ino, backing_gen, fuse_gen, attrs_valid) "
          "VALUES (2, ?, ?, ?, 1, 0)"));
  ASSERT_THAT(stmt->Bind(1, Blob(device_bytes)), IsOk());
  ASSERT_THAT(stmt->Bind(2, root.backing_ino), IsOk());
  ASSERT_THAT(stmt->Bind(3, root.backing_gen), IsOk());

  absl::StatusOr<bool> result = stmt->Step();
  ASSERT_FALSE(result.ok());
  EXPECT_EQ(result.status().code(), absl::StatusCode::kAlreadyExists);
}

// Audit F8: deleting an inode row leaves the dentries that pointed at it
// unknown, never a negative ("absent") entry.
TEST_F(MigrateTest, DeletingInodeLeavesDentryUnknown) {
  RootIdentity root = TestRoot();
  ASSERT_THAT(Migrate(db_, root), IsOk());
  std::string device_bytes = root.device_id.Serialize();

  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * inode_stmt,
      db_.Prepared(
          "INSERT INTO inodes "
          "(id, device_id, backing_ino, backing_gen, fuse_gen, attrs_valid) "
          "VALUES (2, ?, 99, 0, 1, 0)"));
  ASSERT_THAT(inode_stmt->Bind(1, Blob(device_bytes)), IsOk());
  ASSERT_THAT(inode_stmt->ExecuteOnce(), IsOk());

  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * dentry_stmt,
      db_.Prepared("INSERT INTO dentries (parent, name, state, inode) "
                   "VALUES (1, ?, 'present', 2)"));
  ASSERT_THAT(dentry_stmt->Bind(1, Blob("child")), IsOk());
  ASSERT_THAT(dentry_stmt->ExecuteOnce(), IsOk());

  ASSERT_THAT(db_.Exec("DELETE FROM inodes WHERE id = 2"), IsOk());

  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * check,
      db_.Prepared(
          "SELECT inode, state FROM dentries WHERE parent = 1 AND name = ?"));
  ASSERT_THAT(check->Bind(1, Blob("child")), IsOk());
  ASSERT_THAT(check->Step(), IsOkAndHolds(true));
  EXPECT_TRUE(check->ColumnIsNull(0));
  EXPECT_EQ(check->Column<std::string>(1), "unknown");
  ASSERT_THAT(check->Step(), IsOkAndHolds(false));
}

TEST_F(MigrateTest, DeletingFilesystemCascadesButRootSurvives) {
  RootIdentity root = TestRoot();
  ASSERT_THAT(Migrate(db_, root), IsOk());

  std::string child_bytes = TestDeviceId(0xCD).Serialize();

  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * fs_stmt,
      db_.Prepared("INSERT INTO filesystems "
                   "(device_id, fstype, parent_inode, boundary_name) "
                   "VALUES (?, ?, 1, ?)"));
  ASSERT_THAT(fs_stmt->Bind(1, Blob(child_bytes)), IsOk());
  ASSERT_THAT(fs_stmt->Bind(2, int64_t{0xEF53}), IsOk());
  ASSERT_THAT(fs_stmt->Bind(3, Blob("mnt")), IsOk());
  ASSERT_THAT(fs_stmt->ExecuteOnce(), IsOk());

  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * inode_stmt,
      db_.Prepared(
          "INSERT INTO inodes "
          "(id, device_id, backing_ino, backing_gen, fuse_gen, attrs_valid) "
          "VALUES (2, ?, 5, 0, 7, 0)"));
  ASSERT_THAT(inode_stmt->Bind(1, Blob(child_bytes)), IsOk());
  ASSERT_THAT(inode_stmt->ExecuteOnce(), IsOk());

  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * dir_stmt,
      db_.Prepared("INSERT INTO directories (inode, children_complete) "
                   "VALUES (2, 0)"));
  ASSERT_THAT(dir_stmt->ExecuteOnce(), IsOk());

  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * dentry_stmt,
      db_.Prepared("INSERT INTO dentries (parent, name, state, inode) "
                   "VALUES (1, ?, 'present', 2)"));
  ASSERT_THAT(dentry_stmt->Bind(1, Blob("mnt")), IsOk());
  ASSERT_THAT(dentry_stmt->ExecuteOnce(), IsOk());

  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * xattr_stmt,
      db_.Prepared("INSERT INTO xattrs (inode, name, state, value) "
                   "VALUES (2, ?, 'present', ?)"));
  ASSERT_THAT(xattr_stmt->Bind(1, Blob("user.foo")), IsOk());
  ASSERT_THAT(xattr_stmt->Bind(2, Blob("bar")), IsOk());
  ASSERT_THAT(xattr_stmt->ExecuteOnce(), IsOk());

  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * symlink_stmt,
      db_.Prepared("INSERT INTO symlinks (inode, target) VALUES (2, ?)"));
  ASSERT_THAT(symlink_stmt->Bind(1, Blob("target")), IsOk());
  ASSERT_THAT(symlink_stmt->ExecuteOnce(), IsOk());

  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * delete_stmt,
      db_.Prepared("DELETE FROM filesystems WHERE device_id = ?"));
  ASSERT_THAT(delete_stmt->Bind(1, Blob(child_bytes)), IsOk());
  ASSERT_THAT(delete_stmt->ExecuteOnce(), IsOk());

  EXPECT_THAT(CountRows(db_, "inodes WHERE id = 2"), IsOkAndHolds(0));
  EXPECT_THAT(CountRows(db_, "directories WHERE inode = 2"), IsOkAndHolds(0));
  EXPECT_THAT(CountRows(db_, "xattrs WHERE inode = 2"), IsOkAndHolds(0));
  EXPECT_THAT(CountRows(db_, "symlinks WHERE inode = 2"), IsOkAndHolds(0));

  // The dentry through which the deleted filesystem was mounted survives as
  // an unknown entry (the mount point still exists), never a negative one.
  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * check,
      db_.Prepared(
          "SELECT inode, state FROM dentries WHERE parent = 1 AND name = ?"));
  ASSERT_THAT(check->Bind(1, Blob("mnt")), IsOk());
  ASSERT_THAT(check->Step(), IsOkAndHolds(true));
  EXPECT_TRUE(check->ColumnIsNull(0));
  EXPECT_EQ(check->Column<std::string>(1), "unknown");

  EXPECT_THAT(CountRows(db_, "inodes WHERE id = 1"), IsOkAndHolds(1));
  EXPECT_THAT(CountRows(db_, "directories WHERE inode = 1"), IsOkAndHolds(1));
}

TEST_F(MigrateTest, DentriesHaveAUsableRowid) {
  RootIdentity root = TestRoot();
  ASSERT_THAT(Migrate(db_, root), IsOk());

  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * insert_a,
      db_.Prepared("INSERT INTO dentries (parent, name, state, inode) "
                   "VALUES (1, ?, 'absent', NULL)"));
  ASSERT_THAT(insert_a->Bind(1, Blob("a")), IsOk());
  ASSERT_THAT(insert_a->ExecuteOnce(), IsOk());

  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * insert_b,
      db_.Prepared("INSERT INTO dentries (parent, name, state, inode) "
                   "VALUES (1, ?, 'absent', NULL)"));
  ASSERT_THAT(insert_b->Bind(1, Blob("b")), IsOk());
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
  std::string device_bytes = root.device_id.Serialize();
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
      db_.Prepared("SELECT schema_version, typeof(source_device_id), "
                   "source_device_id, clean_shutdown FROM cache_state"));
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
  EXPECT_THAT(IsOfOlderSchema(db_), Not(IsOk()));
  EXPECT_THAT(Migrate(db_, TestRoot()), Not(IsOk()));
  EXPECT_THAT(HeldMountsOfThisBoot(db_), Not(IsOk()));
  EXPECT_THAT(LiveDeadConnections(db_, FileDescriptor()), Not(IsOk()));
  EXPECT_THAT(RefuseColdStartOverLiveMount(db_, "cache.db", FileDescriptor()),
              Not(IsOk()));
  sqlite3_progress_handler(db_.Get(), 0, nullptr, nullptr);
}

// Which versions a start replaces: the ones before this build's, no other. A
// cache_state with no version is an error.
TEST_F(MigrateTest, OnlyAKnownEarlierVersionIsOfAnOlderSchema) {
  EXPECT_THAT(IsOfOlderSchema(db_), IsOkAndHolds(false)) << "no cache";
  ASSERT_THAT(Migrate(db_, TestRoot()), IsOk());
  for (int version :
       {0, 1, kSchemaVersion - 1, kSchemaVersion, kSchemaVersion + 1}) {
    ASSERT_THAT(db_.Exec(absl::StrCat(
                    "UPDATE cache_state SET schema_version = ", version)),
                IsOk());
    EXPECT_THAT(IsOfOlderSchema(db_),
                IsOkAndHolds(version >= 1 && version < kSchemaVersion))
        << version;
  }
  ASSERT_THAT(db_.Exec("ALTER TABLE cache_state DROP COLUMN schema_version"),
              IsOk());
  EXPECT_THAT(IsOfOlderSchema(db_), StatusIs(absl::StatusCode::kInternal));
}

// The start's look forgets the connections that are gone, and is an error if
// it cannot. A directory stands in for fusectl (dcfs/fusectl.h).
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
