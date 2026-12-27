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
#include <sched.h>
#include <sys/stat.h>

// WIFEXITED and WEXITSTATUS (the POSIX macros' header).
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>

#include <cerrno>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/fixed_array.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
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
      BackingFstatat(DirFd::kCwd, RunfilesFile(), AT_SYMLINK_NOFOLLOW));
  EXPECT_TRUE(S_ISLNK(link.st_mode));
  absl::FixedArray<char> target(PATH_MAX);
  ASSERT_OK_AND_ASSIGN(
      size_t size, BackingReadlinkat(DirFd::kCwd, RunfilesFile(), target.data(),
                                     target.size()));
  EXPECT_THAT(std::string(target.data(), size), StartsWith("/"));
}

// Measured in Bazel's processwrapper-sandbox (2026-12-19, F1612): a built
// file's target is r-xr-xr-x and opening it for writing is refused (EACCES); a
// source file's is the checkout's own mode, rw-rw-r-- for its owner, which may
// write it, so a source file is not asserted of.
TEST(StageParityTest, ABuiltRunfileCannotBeOpenedForWriting) {
  absl::StatusOr<FileDescriptor> fd =
      BackingOpenat(DirFd::kCwd, BuiltRunfile(), O_WRONLY);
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
      BackingOpenat(DirFd::kCwd, created, O_WRONLY | O_CREAT | O_EXCL,
                    kPrivateMode));
  EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, created, 0), IsOk());
}

TEST(StageParityTest, TheUserIsNotRootAndIsCisWhenTheLauncherStagedTheTree) {
  EXPECT_NE(syscalls::geteuid(), 0u);
  if (TestVariable(kStagedVariable).has_value()) {
    EXPECT_EQ(syscalls::geteuid(), kCiUser.uid);
    EXPECT_EQ(syscalls::getuid(), kCiUser.uid);
    EXPECT_EQ(syscalls::getegid(), kCiUser.gid);
  }
}

// The fields of a /proc file's line, as the words it holds.
std::vector<std::string> Words(std::string_view text) {
  return absl::StrSplit(text, absl::ByAnyChar(" \t\n"), absl::SkipEmpty());
}

// What /proc/self/FILE says, in words.
std::vector<std::string> SelfWords(std::string_view file) {
  absl::StatusOr<std::string> text =
      ReadFileToString(absl::StrCat("/proc/self/", file));
  EXPECT_THAT(text, IsOk()) << file;
  return Words(text.value_or(""));
}

// A launcher that put the test in a namespace of its own (it says so in its
// log, and then /proc/self/mountinfo has the bind) must not show it where CI's
// sandbox does not: every id is its own, setgroups is allowed, nothing
// stops a setuid program, and a user that is not root has no capability.
TEST(StageParityTest, TheUserNamespaceOfTheLauncherShowsNoDifferenceInIds) {
  if (!TestVariable(kStagedVariable).has_value()) GTEST_SKIP();
  EXPECT_THAT(SelfWords("uid_map"),
              ::testing::ElementsAre("0", "0", "4294967295"));
  EXPECT_THAT(SelfWords("gid_map"),
              ::testing::ElementsAre("0", "0", "4294967295"));
  EXPECT_THAT(SelfWords("setgroups"), ::testing::ElementsAre("allow"));
  std::vector<std::string> status = SelfWords("status");
  auto value = [&](std::string_view name) {
    for (size_t at = 0; at + 1 < status.size(); ++at) {
      if (status[at] == name) return status[at + 1];
    }
    return std::string("(missing)");
  };
  EXPECT_EQ(value("NoNewPrivs:"), "0");
  EXPECT_EQ(value("CapEff:"), "0000000000000000");
  EXPECT_EQ(value("CapPrm:"), "0000000000000000");
}

// The options of the mounts at the execroot: of the launcher's bind, and of
// none if it stayed on the disk.
absl::StatusOr<std::vector<std::string>> ExecrootMountOptions() {
  ASSIGN_OR_RETURN(std::string mounts,
                   ReadFileToString("/proc/self/mountinfo"));
  std::vector<std::string> found;
  for (std::string_view line :
       absl::StrSplit(mounts, '\n', absl::SkipEmpty())) {
    std::vector<std::string> words = Words(line);
    // The mount point is the fifth field, the options the sixth.
    constexpr size_t kMountPoint = 4;
    constexpr size_t kOptions = 5;
    if (words.size() <= kOptions) continue;
    if (!absl::EndsWith(words[kMountPoint], "/execroot/_main")) continue;
    found.push_back(words[kOptions]);
  }
  return found;
}

// The tree a namespace binds is read-only and nosuid, whoever the user is;
// a launcher that stayed on the disk has no such mount and nothing to say.
TEST(StageParityTest, WhatTheNamespaceBindsIsReadOnlyAndNosuid) {
  if (!TestVariable(kStagedVariable).has_value()) GTEST_SKIP();
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> found, ExecrootMountOptions());
  for (std::string_view line : found) {
    std::vector<std::string> options =
        absl::StrSplit(line, ',', absl::SkipEmpty());
    EXPECT_THAT(options, ::testing::Contains("ro")) << line;
    EXPECT_THAT(options, ::testing::Contains("nosuid")) << line;
  }
  EXPECT_LE(found.size(), 1u);
}

// A test that makes a user namespace of its own, as some of ours do, still
// can in the launcher's.
TEST(StageParityTest, ATestCanMakeAUserNamespaceOfItsOwn) {
  // CI's own runners may forbid it, and about 1 of 200 of BuildBuddy's
  // executors does, to root too: only a test that the launcher put in a
  // namespace of its own is asked.
  if (!TestVariable(kStagedVariable).has_value()) GTEST_SKIP();
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> found, ExecrootMountOptions());
  if (found.empty()) GTEST_SKIP();
  ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
  if (child == 0) {
    absl::Status unshared = syscalls::unshare(CLONE_NEWUSER);
    syscalls::_exit(unshared.ok() ? 0 : StatusToErrno(unshared));
  }
  int status = 0;
  ASSERT_THAT(syscalls::waitpid(child, &status, 0), IsOk());
  ASSERT_TRUE(WIFEXITED(status));
  EXPECT_EQ(WEXITSTATUS(status), 0) << "the errno of unshare(CLONE_NEWUSER)";
}

TEST(StageParityTest, TheTemporaryDirectoryIsWritable) {
  EXPECT_THAT(
      BackingOpenat(DirFd::kCwd, RequiredVariable("TEST_TMPDIR") + "/written",
                    O_WRONLY | O_CREAT, kPrivateMode),
      IsOk());
}

// And a symlink of the tree can be removed and put back (unlink ok, symlink
// ok, measured as above): the directory is the user's. The link is restored.
// It changes the tree, so it is the last of the tests.
TEST(StageParityTest, ASymlinkOfTheTreeCanBeReplaced) {
  absl::FixedArray<char> target(PATH_MAX);
  ASSERT_OK_AND_ASSIGN(
      size_t size, BackingReadlinkat(DirFd::kCwd, BuiltRunfile(), target.data(),
                                     target.size()));
  std::string where(target.data(), size);
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, BuiltRunfile(), 0), IsOk());
  EXPECT_THAT(BackingSymlinkat(where, DirFd::kCwd, BuiltRunfile()), IsOk());
}

}  // namespace
}  // namespace dcfs
