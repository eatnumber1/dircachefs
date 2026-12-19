// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What CI's sandbox gives a test, asserted of the tree the test runs in
// (tools/README.md, "stage"): the runfiles are symlinks to absolute paths and
// cannot be written, the user is not root, and the temporary directory is
// writable. Run by //tools:stage_parity_test under the launcher on the
// executors, and by CI and a local sandbox as they are.
//
// Root or not is the launcher's to say: the launcher marks a tree it staged
// (kStagedVariable) and then runs the test as kCiUser; a tree without the
// mark is CI's own or a sandbox's, where the user is whoever the runner is,
// which is not root either.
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

TEST(StageParityTest, ARunfileCannotBeOpenedForWriting) {
  absl::StatusOr<FileDescriptor> fd =
      BackingOpenat(DirFd::Cwd(), RunfilesFile(), O_WRONLY);
  ASSERT_FALSE(fd.ok());
  EXPECT_EQ(StatusToErrno(fd.status()), EACCES);
}

TEST(StageParityTest, NoFileCanBeCreatedInTheRunfilesDirectory) {
  absl::StatusOr<FileDescriptor> fd = BackingOpenat(
      DirFd::Cwd(), RequiredVariable("TEST_SRCDIR") + "/_main/tools/created",
      O_WRONLY | O_CREAT | O_EXCL, kPrivateMode);
  ASSERT_FALSE(fd.ok());
  EXPECT_EQ(StatusToErrno(fd.status()), EACCES);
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

}  // namespace
}  // namespace dcfs
