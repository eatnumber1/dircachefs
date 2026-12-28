// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Who can read the cache. It holds the names, attributes, xattrs and link
// targets of directories that a user may not list, so dcfs makes the database
// and its -wal root's alone, and a directory it makes for them too.
// What is there already is the administrator's: dcfs uses it as it is.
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
using ::testing::HasSubstr;
using ::testing::Ne;

constexpr mode_t kPrivateFile = 0600;
constexpr mode_t kPrivateDirectory = 0700;
constexpr mode_t kReadableFile = 0644;

// `path` has the permissions `mode` and belongs to `uid` and `gid`.
void ExpectModeAndOwner(const std::string &path, mode_t mode, uid_t uid = 0,
                        gid_t gid = 0) {
  SCOPED_TRACE(path);
  ASSERT_OK_AND_ASSIGN(struct stat st,
                       BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW));
  EXPECT_EQ(st.st_mode & kModeBits, mode);
  EXPECT_EQ(st.st_uid, uid);
  EXPECT_EQ(st.st_gid, gid);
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

  // The files that dcfs made are root's alone, and alice reads none.
  static void ExpectPrivate(const std::string &database) {
    for (const std::string &path : {database, absl::StrCat(database, "-wal")}) {
      ExpectModeAndOwner(path, kPrivateFile);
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

TEST_F(CachePermissionsTest, AMissingDirectoryIsMadeRootsAlone) {
  std::string made = absl::StrCat(directory_, "/new");
  std::string database = absl::StrCat(made, "/dcfs.db");
  ASSERT_THAT(Start(database), IsOk());
  ExpectModeAndOwner(made, kPrivateDirectory);
  ExpectPrivate(database);
}

TEST_F(CachePermissionsTest, NewFilesInADirectoryOthersReadAreRootsAlone) {
  constexpr mode_t kPublicDirectory = 0755;
  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, directory_, kPublicDirectory, 0),
              IsOk());
  ASSERT_THAT(Start(database_), IsOk());
  ExpectModeAndOwner(directory_, kPublicDirectory);
  ExpectPrivate(database_);
  // It is the files' modes that keep alice out: another file there she reads.
  std::string readable = absl::StrCat(directory_, "/readable");
  ASSERT_THAT(MakeFile(readable, kReadableFile), IsOk());
  EXPECT_THAT(CatAsAlice(readable), IsOkAndHolds(0));
}

// Looser and stricter than dcfs's own 0600, over a source that is root's alone.
TEST_F(CachePermissionsTest, ADatabaseKeepsTheModeItHas) {
  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, source_, kPrivateDirectory, 0),
              IsOk());
  for (mode_t mode : {0644U, 0666U, 0400U}) {
    std::string database = absl::StrCat(directory_, "/", mode, ".db");
    SCOPED_TRACE(database);
    ASSERT_THAT(MakeFile(database, mode), IsOk());
    ASSERT_THAT(Start(database), IsOk());
    ExpectModeAndOwner(database, mode);
    ASSERT_THAT(mount_->Unmount(), IsOk());
    ExpectModeAndOwner(database, mode);
    mount_ = nullptr;
  }
}

TEST_F(CachePermissionsTest, ADatabaseKeepsItsOwner) {
  ASSERT_THAT(MakeFile(database_, kReadableFile, kAliceUid, kAliceGid), IsOk());
  ASSERT_THAT(Start(database_), IsOk());
  ExpectModeAndOwner(database_, kReadableFile, kAliceUid, kAliceGid);
}

TEST_F(CachePermissionsTest, ACacheDbThatIsADirectoryIsRefusedByName) {
  EXPECT_THAT(Start(directory_),
              StatusIs(_, HasSubstr(absl::StrCat("Is a directory; cache_db=",
                                                 directory_))));
}

// The -wal and the mark (dcfs/cache_mark.h) are beside the file that the
// symlink leads to, where a start with either name looks for them.
TEST_F(CachePermissionsTest, ASymlinkToTheDatabaseIsFollowed) {
  std::string other = absl::StrCat(directory_, "/other");
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, other, kPrivateDirectory), IsOk());
  std::string target = absl::StrCat(other, "/target.db");
  ASSERT_THAT(MakeFile(target, kPrivateFile), IsOk());
  ASSERT_THAT(BackingSymlinkat("other/target.db", DirFd::kCwd, database_),
              IsOk());
  ASSERT_THAT(Start(database_), IsOk());
  ExpectPrivate(target);
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstatat(DirFd::kCwd, database_,
                                                      AT_SYMLINK_NOFOLLOW));
  EXPECT_TRUE(S_ISLNK(st.st_mode));
  // The end of a request makes the mark, and the unmount waits for that.
  ASSERT_THAT(BackingFstatat(DirFd::kCwd, "/mnt", 0), IsOk());
  ASSERT_THAT(mount_->Unmount(), IsOk());
  mount_ = nullptr;
  ExpectModeAndOwner(absl::StrCat(target, "-recorded"), kPrivateFile);
  EXPECT_THAT(
      BackingFstatat(DirFd::kCwd, absl::StrCat(database_, "-recorded"), 0),
      StatusIs(absl::StatusCode::kNotFound));
}

}  // namespace
}  // namespace dcfs
