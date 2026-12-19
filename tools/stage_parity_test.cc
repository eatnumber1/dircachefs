// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What CI's sandbox gives a test, asserted of the tree the test runs in
// (tools/README.md, "stage"): the runfiles are absolute symlinks, the built
// ones cannot be written, the directories are the user's, the user is not root,
// and the temporary directory is writable. Run by //tools:stage_parity_test
// under the launcher on the executors, and by CI and a sandbox as they are.
//
// Root or not is the launcher's to say: it marks a tree it staged
// (kStagedVariable) and runs the test as kCiUser; a tree without the mark is
// CI's own or a sandbox's, where the user is the runner, not root either.
#include <fcntl.h>
#include <linux/limits.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstddef>
#include <string>

#include "absl/container/fixed_array.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/stage.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::StartsWith;

// chosen: rw-------, the mode of a file made only to see whether it can be.
constexpr mode_t kPrivateMode = 0600;

// A file of this test's own runfiles: its data.
std::string RunfilesFile() {
  return RequiredVariable("TEST_SRCDIR") + "/_main/tools/stage.h";
}

// A built file of the runfiles: the test's own program.
std::string BuiltRunfile() {
  return RequiredVariable("TEST_SRCDIR") + "/_main/tools/stage_parity";
}

TEST(StageParityTest, ARunfileIsASymlinkToAnAbsolutePath) {
  ASSERT_OK_AND_ASSIGN(
      struct stat link,
      BackingFstatat(DirFd::Cwd(), RunfilesFile(), AT_SYMLINK_NOFOLLOW));
  EXPECT_TRUE(S_ISLNK(link.st_mode));
  absl::FixedArray<char> target(PATH_MAX);
  ASSERT_OK_AND_ASSIGN(size_t size,
                       BackingReadlinkat(DirFd::Cwd(), RunfilesFile(),
                                         target.data(), target.size()));
  EXPECT_THAT(std::string(target.data(), size), StartsWith("/"));
}

// Measured in Bazel's processwrapper-sandbox (2026-12-19, F1612): a built
// file's target is r-xr-xr-x and opening it for writing is refused (EACCES); a
// source file's is the checkout's own mode, rw-rw-r-- for its owner, which may
// write it, so a source file is not asserted of.
TEST(StageParityTest, ABuiltRunfileCannotBeOpenedForWriting) {
  absl::StatusOr<FileDescriptor> fd =
      BackingOpenat(DirFd::Cwd(), BuiltRunfile(), O_WRONLY);
  ASSERT_FALSE(fd.ok());
  EXPECT_EQ(StatusToErrno(fd.status()), EACCES);
}

// Measured in the same sandbox: the test's working directory, its runfiles
// directory and the directories below are the user's own (mode rwxrwxr-x),
// and a file made in them is made and removed again (create ok, remove ok).
TEST(StageParityTest, AFileCanBeCreatedAndRemovedInTheRunfilesDirectory) {
  std::string created =
      RequiredVariable("TEST_SRCDIR") + "/_main/tools/created";
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      BackingOpenat(DirFd::Cwd(), created, O_WRONLY | O_CREAT | O_EXCL,
                    kPrivateMode));
  EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), created, 0), IsOk());
}

TEST(StageParityTest, TheUserIsNotRootAndIsCisWhenTheLauncherStagedTheTree) {
  EXPECT_NE(syscalls::geteuid(), 0u);
  if (TestVariable(kStagedVariable).has_value()) {
    EXPECT_EQ(syscalls::geteuid(), kCiUser.uid);
    EXPECT_EQ(syscalls::getuid(), kCiUser.uid);
    EXPECT_EQ(syscalls::getegid(), kCiUser.gid);
  }
}

TEST(StageParityTest, TheTemporaryDirectoryIsWritable) {
  EXPECT_THAT(
      BackingOpenat(DirFd::Cwd(), RequiredVariable("TEST_TMPDIR") + "/written",
                    O_WRONLY | O_CREAT, kPrivateMode),
      IsOk());
}

// And a symlink of the tree can be removed and put back (unlink ok, symlink
// ok, measured as above): the directory is the user's. The link is restored.
// It changes the tree, so it is the last of the tests.
TEST(StageParityTest, ASymlinkOfTheTreeCanBeReplaced) {
  absl::FixedArray<char> target(PATH_MAX);
  ASSERT_OK_AND_ASSIGN(size_t size,
                       BackingReadlinkat(DirFd::Cwd(), BuiltRunfile(),
                                         target.data(), target.size()));
  std::string where(target.data(), size);
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), BuiltRunfile(), 0), IsOk());
  EXPECT_THAT(BackingSymlinkat(where, DirFd::Cwd(), BuiltRunfile()), IsOk());
}

}  // namespace
}  // namespace dcfs
