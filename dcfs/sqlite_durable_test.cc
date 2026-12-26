// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Connection::MakeDurable's fsync of the WAL, seen through a link-time fake
// of fsync (-Wl,--wrap=fsync, in a target of its own): SQLite's unix VFS
// syncs a file with fsync (it defines fdatasync to fsync unless built with
// HAVE_FDATASYNC). The fake records every fsync's descriptor and forwards
// to the real one unless a test armed a failure.

#include <fcntl.h>
#include <sys/stat.h>

#include <cerrno>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "dcfs/sqlite.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "sqlite3.h"

namespace dcfs::sqlite3 {
namespace {

// The descriptors fsync was called on, in order.
std::vector<int> &Fsyncs() {
  static absl::NoDestructor<std::vector<int>> fsyncs;
  return *fsyncs;
}

// The errno every fsync fails with, or 0 for the real fsync.
int &FsyncFailure() {
  static int failure = 0;
  return failure;
}

}  // namespace
}  // namespace dcfs::sqlite3

extern "C" {

int __real_fsync(int fd);
// The prototype of the function the linker's --wrap calls instead.
decltype(__real_fsync) __wrap_fsync;

int __wrap_fsync(int fd) {
  dcfs::sqlite3::Fsyncs().push_back(fd);
  if (dcfs::sqlite3::FsyncFailure() != 0) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "fsync"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    errno = dcfs::sqlite3::FsyncFailure();
    return -1;
  }
  return __real_fsync(fd);
}

}  // extern "C"

namespace dcfs::sqlite3 {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::_;
using ::testing::Each;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

class MakeDurableTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // gtest's TempDir is TEST_TMPDIR, with a slash.
    path_ = absl::StrCat(
        ::testing::TempDir(),
        ::testing::UnitTest::GetInstance()->current_test_info()->name(),
        ".sqlite");
    ASSERT_OK_AND_ASSIGN(conn_, ConnectionFactory{.path = path_}.Open());
    // A NORMAL commit: written to the WAL, not fsynced.
    ASSERT_THAT(conn_->Exec("CREATE TABLE t (id INTEGER PRIMARY KEY)"), IsOk());
    Fsyncs().clear();
  }

  void TearDown() override { FsyncFailure() = 0; }

  // The WAL's inode: what each recorded descriptor is compared against.
  ino_t WalInode() const {
    absl::StatusOr<struct stat> st =
        BackingFstatat(DirFd::kCwd, absl::StrCat(path_, "-wal"));
    EXPECT_THAT(st, IsOk());
    return st.ok() ? st->st_ino : 0;
  }

  // The inodes of the descriptors fsync was called on.
  static std::vector<ino_t> FsyncedInodes() {
    std::vector<ino_t> inodes;
    for (int fd : Fsyncs()) {
      absl::StatusOr<struct stat> st = BackingFstat(BorrowedFd(fd).get());
      EXPECT_THAT(st, IsOk()) << fd;
      inodes.push_back(st.ok() ? st->st_ino : 0);
    }
    return inodes;
  }

  std::string path_;
  absl::StatusOr<Connection> conn_ = absl::UnknownError("not opened");
};

TEST_F(MakeDurableTest, FsyncsTheWalOnce) {
  ASSERT_THAT(conn_->MakeDurable(), IsOk());

  EXPECT_THAT(FsyncedInodes(), ElementsAre(WalInode()));
  EXPECT_THAT(conn_->CommittedSinceDurable(), IsOkAndHolds(false));
}

// A NORMAL commit fsyncs nothing: the durable point is the only fsync.
TEST_F(MakeDurableTest, NormalCommitDoesNotFsync) {
  ASSERT_THAT(conn_->Exec("INSERT INTO t VALUES (1)"), IsOk());

  EXPECT_THAT(Fsyncs(), IsEmpty());
}

// A failed fsync is reported, and every later durable point fails with it,
// though its own fsync would return 0: Linux reports a writeback error once
// (see MakeDurable). No durable point is recorded: CommittedSinceDurable()
// stays true.
TEST_F(MakeDurableTest, FailedFsyncFailsEveryLaterDurablePoint) {
  FsyncFailure() = EIO;

  absl::Status status = conn_->MakeDurable();

  EXPECT_THAT(GetSqliteCodeFromStatus(status),
              IsOkAndHolds(SQLITE_IOERR_FSYNC));
  EXPECT_EQ(StatusToErrno(status), EIO);
  EXPECT_THAT(status, StatusIs(_, HasSubstr("WAL")));
  EXPECT_THAT(conn_->CommittedSinceDurable(), IsOkAndHolds(true));
  FsyncFailure() = 0;
  absl::Status later = conn_->MakeDurable();
  EXPECT_THAT(GetSqliteCodeFromStatus(later), IsOkAndHolds(SQLITE_IOERR_FSYNC));
  EXPECT_EQ(StatusToErrno(later), EIO);
  EXPECT_THAT(conn_->CommittedSinceDurable(), IsOkAndHolds(true));
}

// A kSync transaction whose COMMIT's fsync of the WAL fails (walFrames in
// wal.c, SQLite 3.53.4) after a NORMAL commit: SQLite rolls it back and it
// reports the failure, and every later durable point fails with it, though
// its own fsync would return 0 (Linux reported the error to the commit's:
// see MakeDurable). No durable point is recorded.
TEST_F(MakeDurableTest, FailedSyncCommitFailsEveryLaterDurablePoint) {
  FsyncFailure() = EIO;

  absl::Status commit = conn_->Transaction(
      [&] { return conn_->Exec("INSERT INTO t VALUES (1)"); },
      Durability::kSync);

  EXPECT_THAT(GetSqliteCodeFromStatus(commit),
              IsOkAndHolds(SQLITE_IOERR_FSYNC));
  EXPECT_THAT(FsyncedInodes(), Each(WalInode()));
  FsyncFailure() = 0;
  for (int i = 0; i < 2; ++i) {
    absl::Status status = conn_->MakeDurable();
    EXPECT_THAT(GetSqliteCodeFromStatus(status),
                IsOkAndHolds(SQLITE_IOERR_FSYNC))
        << i;
    EXPECT_EQ(StatusToErrno(status), EIO) << i;
    EXPECT_THAT(conn_->CommittedSinceDurable(), IsOkAndHolds(true)) << i;
  }
}

// The failure the connection holds is what main.cc reads to
// end the daemon (SessionLoop's end check): OK until an fsync of the WAL
// fails, then that failure, still after the connection is closed.
TEST_F(MakeDurableTest, StorageFailureIsTheHeldFailure) {
  EXPECT_THAT(conn_->StorageFailure(), IsOk());
  FsyncFailure() = EIO;

  absl::Status failed = conn_->MakeDurable();

  EXPECT_THAT(GetSqliteCodeFromStatus(failed),
              IsOkAndHolds(SQLITE_IOERR_FSYNC));
  EXPECT_EQ(conn_->StorageFailure(), failed);
  FsyncFailure() = 0;
  ASSERT_THAT(conn_->Close(), IsOk());
  EXPECT_EQ(conn_->StorageFailure(), failed);
}

// A connection that holds a failed fsync of the WAL refuses a
// kSync transaction with that failure, before it begins: its COMMIT's own
// fsync would return 0 (Linux reported the error to the failed one: see
// MakeDurable), so it would report a durability it cannot give. Nothing
// is fsynced, and no transaction is left open.
TEST_F(MakeDurableTest, APoisonedConnectionRefusesASyncTransaction) {
  FsyncFailure() = EIO;
  ASSERT_THAT(conn_->MakeDurable(), StatusIs(_, HasSubstr("WAL")));
  FsyncFailure() = 0;
  Fsyncs().clear();

  absl::Status commit = conn_->Transaction(
      [&] { return conn_->Exec("INSERT INTO t VALUES (1)"); },
      Durability::kSync);

  EXPECT_THAT(GetSqliteCodeFromStatus(commit),
              IsOkAndHolds(SQLITE_IOERR_FSYNC));
  EXPECT_EQ(StatusToErrno(commit), EIO);
  EXPECT_THAT(Fsyncs(), IsEmpty());
  EXPECT_FALSE(conn_->InTransaction());
}

// A kNormal transaction promises no durability, so a poisoned connection
// still commits one (the request the failure came in finishes its work).
TEST_F(MakeDurableTest, APoisonedConnectionStillCommitsANormalTransaction) {
  FsyncFailure() = EIO;
  ASSERT_THAT(conn_->MakeDurable(), StatusIs(_, HasSubstr("WAL")));
  FsyncFailure() = 0;

  EXPECT_THAT(conn_->Transaction(
                  [&] { return conn_->Exec("INSERT INTO t VALUES (1)"); }),
              IsOk());
}

// The clean shutdown's checkpoint (Connection::Checkpoint) fsyncs the WAL
// before it copies a frame (walCheckpoint in wal.c, SQLite 3.53.4): a
// failure there is held as a durable point's is, and every later durable
// point returns it.
TEST_F(MakeDurableTest, FailedCheckpointFailsEveryLaterDurablePoint) {
  ASSERT_THAT(conn_->Exec("INSERT INTO t VALUES (1)"), IsOk());
  FsyncFailure() = EIO;

  absl::Status checkpoint = conn_->Checkpoint();

  EXPECT_THAT(GetSqliteCodeFromStatus(checkpoint),
              IsOkAndHolds(SQLITE_IOERR_FSYNC));
  FsyncFailure() = 0;
  absl::Status later = conn_->MakeDurable();
  EXPECT_THAT(GetSqliteCodeFromStatus(later), IsOkAndHolds(SQLITE_IOERR_FSYNC));
  EXPECT_EQ(StatusToErrno(later), EIO);
}

// A poisoned connection closes without SQLite's checkpoint on
// close, which would copy the WAL's frames into the database file and
// delete the WAL (sqlite3WalClose in wal.c, SQLite 3.53.4): the files stay
// as the failure left them, to be renamed aside for forensics.
TEST_F(MakeDurableTest, APoisonedConnectionClosesWithoutACheckpoint) {
  ASSERT_THAT(conn_->Exec("INSERT INTO t VALUES (1)"), IsOk());
  FsyncFailure() = EIO;
  ASSERT_THAT(conn_->MakeDurable(), StatusIs(_, HasSubstr("WAL")));
  FsyncFailure() = 0;
  Fsyncs().clear();

  ASSERT_THAT(conn_->Close(), IsOk());

  absl::StatusOr<struct stat> wal =
      BackingFstatat(DirFd::kCwd, absl::StrCat(path_, "-wal"));
  ASSERT_THAT(wal, IsOk());
  EXPECT_GT(wal->st_size, 0);
  EXPECT_THAT(Fsyncs(), IsEmpty());
}

// A COMMIT that fails for a cause other than the cache's storage is no
// failure of a durable point: here a deferred foreign key a row of the
// transaction breaks, which SQLite checks at the COMMIT, before it writes
// the WAL (https://sqlite.org/foreignkeys.html, "Deferred Foreign Key
// Constraints").
TEST_F(MakeDurableTest, ConstraintFailedCommitIsNoFailure) {
  ASSERT_THAT(conn_->Exec("CREATE TABLE child (parent INTEGER REFERENCES t "
                          "DEFERRABLE INITIALLY DEFERRED)"),
              IsOk());

  EXPECT_THAT(conn_->Transaction(
                  [&] { return conn_->Exec("INSERT INTO child VALUES (7)"); }),
              StatusIs(absl::StatusCode::kFailedPrecondition));

  EXPECT_THAT(conn_->MakeDurable(), IsOk());
  EXPECT_THAT(conn_->CommittedSinceDurable(), IsOkAndHolds(false));
}

// A commit that leaves the WAL at 1000 frames or more is followed by
// SQLite's checkpoint (the autocheckpoint: SQLITE_DEFAULT_WAL_AUTOCHECKPOINT
// in sqliteLimit.h, SQLite 3.53.4), which fsyncs the WAL before it copies a
// frame (walCheckpoint in wal.c). 5 MiB in one blob is over 1280 overflow
// pages of 4096 bytes (the default page size), each a frame.
constexpr std::string_view kCheckpointingInsert =
    "INSERT INTO b VALUES (zeroblob(5242880))";

// Row F1581: the autocheckpoint's fsync of the WAL fails. The commit stands
// (the checkpoint follows it), and the failure is the next durable point's
// and every later one's, though their own fsync would return 0 (Linux
// reported the error to the checkpoint's: see MakeDurable). No durable
// point is recorded.
TEST_F(MakeDurableTest, FailedAutocheckpointFailsEveryLaterDurablePoint) {
  ASSERT_THAT(conn_->Exec("CREATE TABLE b (x BLOB)"), IsOk());
  FsyncFailure() = EIO;

  ASSERT_THAT(conn_->Exec(kCheckpointingInsert), IsOk());

  // The checkpoint's fsync of the WAL, the one fsync the commit made: it
  // stops at the failure.
  EXPECT_THAT(FsyncedInodes(), ElementsAre(WalInode()));
  FsyncFailure() = 0;
  for (int i = 0; i < 2; ++i) {
    absl::Status status = conn_->MakeDurable();
    EXPECT_THAT(GetSqliteCodeFromStatus(status),
                IsOkAndHolds(SQLITE_IOERR_FSYNC))
        << i;
    EXPECT_EQ(StatusToErrno(status), EIO) << i;
    EXPECT_THAT(conn_->CommittedSinceDurable(), IsOkAndHolds(true)) << i;
  }
}

// An autocheckpoint that fails for a cause other than the cache's storage
// is no failure of a durable point: here SQLITE_LOCKED, which the
// checkpoint returns while a statement of the same connection still reads
// (sqlite3BtreeCheckpoint in btree.c, SQLite 3.53.4). It fsynced nothing.
TEST_F(MakeDurableTest, LockedAutocheckpointIsNoFailure) {
  ASSERT_THAT(conn_->Exec("CREATE TABLE b (x BLOB)"), IsOk());
  ASSERT_THAT(conn_->Exec("INSERT INTO t VALUES (1)"), IsOk());
  ASSERT_OK_AND_ASSIGN(Statement * reader, conn_->Prepared("SELECT id FROM t"));
  ASSERT_THAT(reader->Step(), IsOkAndHolds(true));

  ASSERT_THAT(conn_->Exec(kCheckpointingInsert), IsOk());

  EXPECT_THAT(Fsyncs(), IsEmpty());
  ASSERT_THAT(reader->Reset(), IsOk());
  EXPECT_THAT(conn_->MakeDurable(), IsOk());
  EXPECT_THAT(conn_->CommittedSinceDurable(), IsOkAndHolds(false));
}

}  // namespace
}  // namespace dcfs::sqlite3
