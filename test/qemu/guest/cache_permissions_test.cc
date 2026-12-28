// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Who can read the cache. It holds the names, attributes, xattrs and link
// targets of directories that a user may not list, so dcfs makes the database
// and its -wal and -shm root's alone, and refuses to start on a file that
// another user made, that is a symlink, or that grants more than SOURCE's root
// directory does: a user who can write the cache's directory could have left it
// there. The comments name the checks of the shell script this replaced.
#include <fcntl.h>
#include <sys/stat.h>

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::_;
using ::testing::AllOf;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::Ne;
using ::testing::Not;

constexpr mode_t kPrivateFile = 0600;
constexpr mode_t kPrivateDirectory = 0700;
constexpr mode_t kReadableFile = 0644;
constexpr std::string_view kTooOpenDirectory = "is group- or world-accessible";
constexpr std::string_view kTooOpenFile =
    "grants more access than the backing root";
constexpr std::string_view kAlicesFile = "owned by uid 1000";

// The database and the files SQLite can keep beside it. dcfs makes no -shm, but
// one can be there before it starts.
std::vector<std::string> CacheFiles(std::string_view database) {
  return {std::string(database), absl::StrCat(database, "-wal"),
          absl::StrCat(database, "-shm")};
}

// `path` has the permissions `mode` and is root's.
void ExpectRootsWithMode(const std::string &path, mode_t mode) {
  SCOPED_TRACE(path);
  ASSERT_OK_AND_ASSIGN(struct stat st,
                       BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW));
  EXPECT_EQ(st.st_mode & kModeBits, mode);
  EXPECT_EQ(st.st_uid, 0U);
  EXPECT_EQ(st.st_gid, 0U);
}

// How cat(1) of `path` ends when alice, an unprivileged user, runs it.
absl::StatusOr<int> CatAsAlice(const std::string &path) {
  std::vector<std::string> argv = {"cat", path};
  ProgramSetting as_alice = {
      .credentials = ChildCredentials{.uid = kAliceUid, .gid = kAliceGid}};
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram("/bin/cat", argv, Capture::kOutput, as_alice));
  return run.wait_status;
}

class CachePermissionsTest : public ::testing::Test {
 protected:
  // SOURCE's root directory is root's, mode 0755, unless a test changes it.
  void SetUp() override {
    ASSERT_THAT(Mkdir(source_), IsOk());
    ASSERT_THAT(BackingMkdirat(DirFd::kCwd, directory_, kPrivateDirectory),
                IsOk());
  }

  void TearDown() override {
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
  }

  absl::Status Start(const std::string &database) {
    ASSIGN_OR_RETURN(mount_, StartDcfsMount({.source = source_,
                                             .mountpoint = "/mnt",
                                             .cache_db = database}));
    return absl::OkStatus();
  }

  // An empty file made before dcfs starts.
  static absl::Status MakeFile(const std::string &path, mode_t mode,
                               uid_t uid = 0, gid_t gid = 0) {
    RETURN_IF_ERROR(WriteFile(path));
    RETURN_IF_ERROR(BackingFchownat(DirFd::kCwd, path, uid, gid, 0));
    return BackingFchmodat(DirFd::kCwd, path, mode, 0);
  }

  // dcfs does not start, and says `why`.
  void ExpectRefused(std::string_view why) {
    EXPECT_THAT(Start(database_), StatusIs(_, HasSubstr(why)));
  }

  // The files that dcfs made are root's alone, and alice reads none.
  static void ExpectPrivate(const std::string &database) {
    for (const std::string &path : {database, absl::StrCat(database, "-wal")}) {
      ExpectRootsWithMode(path, kPrivateFile);
      EXPECT_THAT(CatAsAlice(path), IsOkAndHolds(Ne(0))) << path;
    }
  }

  std::string name_ =
      ::testing::UnitTest::GetInstance()->current_test_info()->name();
  std::string source_ = absl::StrCat(TestTmp(), "/", name_);
  std::string directory_ = absl::StrCat("/cache/", name_);
  std::string database_ = absl::StrCat(directory_, "/dcfs.db");
  std::unique_ptr<DaemonMount> absl_nullable mount_;
};

// case1-*.
TEST_F(CachePermissionsTest, ADirectoryOthersReadIsWarnedOf) {
  constexpr mode_t kPublicDirectory = 0755;
  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, directory_, kPublicDirectory, 0),
              IsOk());
  ASSERT_THAT(Start(database_), IsOk());
  ExpectPrivate(database_);
  EXPECT_THAT(mount_->Log(), IsOkAndHolds(HasSubstr(kTooOpenDirectory)));
  // It is the files' modes that keep alice out: another file there she reads.
  std::string readable = absl::StrCat(directory_, "/readable");
  ASSERT_THAT(MakeFile(readable, kReadableFile), IsOk());
  EXPECT_THAT(CatAsAlice(readable), IsOkAndHolds(0));
}

// case2-*.
TEST_F(CachePermissionsTest, AMissingDirectoryIsMadeRootsAlone) {
  std::string made = absl::StrCat(directory_, "/new");
  std::string database = absl::StrCat(made, "/dcfs.db");
  ASSERT_THAT(Start(database), IsOk());
  ExpectRootsWithMode(made, kPrivateDirectory);
  ExpectPrivate(database);
  EXPECT_THAT(mount_->Log(), IsOkAndHolds(Not(HasSubstr(kTooOpenDirectory))));
}

// case3-*: as a dcfs from before the check left them.
TEST_F(CachePermissionsTest, RootsOwnReadableFilesAreTightened) {
  for (const std::string &path : CacheFiles(database_)) {
    ASSERT_THAT(MakeFile(path, kReadableFile), IsOk());
  }
  ASSERT_THAT(Start(database_), IsOk());
  for (const std::string &path : CacheFiles(database_)) {
    ExpectRootsWithMode(path, kPrivateFile);
  }
  EXPECT_THAT(mount_->Log(), IsOkAndHolds(HasSubstr("tightened to 0600")));
}

// case4-*, case9w-*, case9s-*. Had dcfs opened the target, it would have
// tightened its mode.
TEST_F(CachePermissionsTest, ASymlinkIsRefusedAndItsTargetNotOpened) {
  std::string target = absl::StrCat(directory_, "/target");
  ASSERT_THAT(WriteFile(target, "untouched"), IsOk());
  for (const std::string &path : CacheFiles(database_)) {
    SCOPED_TRACE(path);
    ASSERT_THAT(BackingSymlinkat("target", DirFd::kCwd, path), IsOk());
    ExpectRefused(absl::StrCat(path, " is a symlink"));
    ASSERT_OK_AND_ASSIGN(
        struct stat st, BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW));
    EXPECT_TRUE(S_ISLNK(st.st_mode));
    EXPECT_THAT(ReadFileToString(target), IsOkAndHolds("untouched"));
    ExpectRootsWithMode(target, kReadableFile);
    ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, path, 0), IsOk());
  }
}

// case5-*, case10w-*, case10s-*.
TEST_F(CachePermissionsTest, AnotherUsersFileIsRefusedAndLeftAsItIs) {
  for (const std::string &path : CacheFiles(database_)) {
    SCOPED_TRACE(path);
    ASSERT_THAT(MakeFile(path, kReadableFile, kAliceUid), IsOk());
    ExpectRefused(absl::StrCat(path, " grants more access"));
    ExpectRefused(kAlicesFile);
    EXPECT_THAT(
        BackingFstatat(DirFd::kCwd, path),
        IsOkAndHolds(AllOf(Field(&stat::st_uid, kAliceUid),
                           Field(&stat::st_mode, S_IFREG | kReadableFile))));
    ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, path, 0), IsOk());
  }
}

// case6-*: both modes are named.
TEST_F(CachePermissionsTest, AFileMoreReadableThanTheSourceIsRefused) {
  ASSERT_THAT(MakeFile(database_, kReadableFile), IsOk());
  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, source_, kPrivateDirectory, 0),
              IsOk());
  ExpectRefused(kTooOpenFile);
  ExpectRefused("is mode 0644");
  ExpectRefused("the backing root is mode 0700");
}

// case7-*: the source's root directory grants others no write.
TEST_F(CachePermissionsTest, AFileMoreWritableThanTheSourceIsRefused) {
  constexpr mode_t kWritableFile = 0666;
  ASSERT_THAT(MakeFile(absl::StrCat(database_, "-shm"), kWritableFile), IsOk());
  ExpectRefused(kTooOpenFile);
}

// case8-*.
TEST_F(CachePermissionsTest, AFileAnotherGroupReadsIsRefused) {
  constexpr mode_t kGroupFile = 0640;
  ASSERT_THAT(
      MakeFile(absl::StrCat(database_, "-wal"), kGroupFile, 0, kAliceGid),
      IsOk());
  ExpectRefused(kTooOpenFile);
}

// case11-*.
TEST_F(CachePermissionsTest, AFifoIsRefused) {
  ASSERT_THAT(BackingMknodat(DirFd::kCwd, database_, S_IFIFO | kPrivateFile, 0),
              IsOk());
  ExpectRefused("is not a regular file");
}

// case12-*.
TEST_F(CachePermissionsTest, AFileOfTheSourcesOwnerIsTaken) {
  ASSERT_THAT(MakeFile(database_, kPrivateFile, kAliceUid, kAliceGid), IsOk());
  ExpectRefused(kAlicesFile);
  ASSERT_THAT(BackingFchownat(DirFd::kCwd, source_, kAliceUid, kAliceGid, 0),
              IsOk());
  EXPECT_THAT(Start(database_), IsOk());
}

}  // namespace
}  // namespace dcfs
