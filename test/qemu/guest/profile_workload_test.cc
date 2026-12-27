// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The workload that the profile of the release build is recorded from
// (dcfs/main.proftext; tools/release_build.bzl): cold and warm listings and
// reads, creates, writes with and without fsync, attribute changes, links,
// renames and removals, and a start on a filled cache. Two targets run it:
// profile_recording_test boots the plain daemon, whose counters `bazel
// coverage --config=record_profile` keeps, and release_build_test the daemon
// built as the release is, LTO and profile included. What the daemon served
// must be what the backing filesystem holds.

#include <memory>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// guest/init made /mnt.
constexpr std::string_view kMnt = "/mnt";
// chosen: the sizes of the tree, so that a run under emulation takes about a
// minute and each kind of request is served thousands of times.
constexpr int kOldDirs = 10;
constexpr int kOldFilesPerDir = 60;
constexpr int kNewFiles = 150;
constexpr int kLinkedFiles = 40;
constexpr int kRenamedFiles = 100;
constexpr int kReplacedFiles = 30;

// A shell command, with its output thrown away.
absl::Status Shell(std::string_view command) {
  return RunCommand(
      {"/bin/sh", "-c", absl::StrCat("(", command, ") >/dev/null")});
}

// The tree that dcfs finds on the backing filesystem at its first start.
absl::Status MakeOldTree(std::string_view src) {
  std::string old = absl::StrCat(src, "/old");
  RETURN_IF_ERROR(Mkdir(old));
  for (int d = 0; d < kOldDirs; ++d) {
    std::string dir = absl::StrCat(old, "/d", d);
    RETURN_IF_ERROR(Mkdir(dir));
    RETURN_IF_ERROR(Mkdir(absl::StrCat(dir, "/sub")));
    for (int i = 0; i < kOldFilesPerDir; ++i) {
      RETURN_IF_ERROR(WriteFile(absl::StrCat(dir, "/file_", i, ".txt"),
                                absl::StrCat("file ", d, " ", i, "\n")));
    }
    RETURN_IF_ERROR(
        syscalls::symlink("../d0/file_1.txt", absl::StrCat(dir, "/link")));
  }
  return absl::OkStatus();
}

// Listings, attributes, symlinks and contents of all of the mount.
absl::Status ReadAll() {
  RETURN_IF_ERROR(Shell(absl::StrCat("ls -lR ", kMnt)));
  RETURN_IF_ERROR(Shell(absl::StrCat("find ", kMnt, " -type f -size +0")));
  RETURN_IF_ERROR(
      Shell(absl::StrCat("find ", kMnt, " -type l -exec readlink {} ';'")));
  RETURN_IF_ERROR(
      Shell(absl::StrCat("find ", kMnt, "/old -type f -exec cat {} +")));
  return Shell(absl::StrCat("du -s ", kMnt));
}

// Changes of every common kind, below a new directory `name` of the mount.
absl::Status Change(std::string_view name) {
  std::string dir = absl::StrCat(kMnt, "/", name);
  auto file = [&dir](std::string_view stem, int i) {
    return absl::StrCat(dir, "/", stem, i);
  };
  RETURN_IF_ERROR(Mkdir(dir));
  RETURN_IF_ERROR(Shell(absl::StrCat("cp -a ", kMnt, "/old ", dir, "/copy")));
  for (int i = 0; i < kNewFiles; ++i) {
    RETURN_IF_ERROR(WriteFile(file("f", i), "content\n"));
    RETURN_IF_ERROR(Shell(absl::StrCat("echo more >>", file("f", i))));
  }
  for (int i = 0; i < kLinkedFiles; ++i) {
    RETURN_IF_ERROR(
        Shell(absl::StrCat("dd if=/dev/zero of=", file("big", i),
                           " bs=4k count=32 conv=fsync 2>/dev/null")));
    RETURN_IF_ERROR(syscalls::chmod(file("f", i), 0600));
    RETURN_IF_ERROR(Shell(absl::StrCat("touch ", file("f", i))));
    RETURN_IF_ERROR(
        Shell(absl::StrCat("ln ", file("f", i), " ", file("hard", i))));
    RETURN_IF_ERROR(syscalls::symlink(absl::StrCat("f", i), file("soft", i)));
  }
  for (int i = 0; i < kRenamedFiles; ++i) {
    RETURN_IF_ERROR(syscalls::rename(file("f", i), file("g", i)));
  }
  // An editor's save: a new file renamed over the old one.
  for (int i = 0; i < kReplacedFiles; ++i) {
    RETURN_IF_ERROR(WriteFile(file("tmp", i), "new\n"));
    RETURN_IF_ERROR(syscalls::rename(file("tmp", i), file("g", i)));
  }
  RETURN_IF_ERROR(
      syscalls::rename(absl::StrCat(dir, "/copy/d1"), absl::StrCat(dir, "/d")));
  RETURN_IF_ERROR(Shell("sync"));
  RETURN_IF_ERROR(Shell(absl::StrCat("rm -r ", dir, "/copy")));
  for (int i = 0; i < kLinkedFiles; ++i) {
    RETURN_IF_ERROR(syscalls::unlink(file("big", i)));
  }
  return absl::OkStatus();
}

TEST(ProfileWorkloadTest, TheMountServesWhatTheBackingFilesystemHolds) {
  std::string src = absl::StrCat(TestTmp(), "/src");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(Mkdir(absl::StrCat(TestTmp(), "/cache")), IsOk());
  ASSERT_THAT(MakeOldTree(src), IsOk());
  // The second start finds the cache that the first one filled.
  for (std::string_view name : {"first", "second"}) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                         StartDcfsMount({.source = src,
                                         .mountpoint = std::string(kMnt),
                                         .cache_db = absl::StrCat(
                                             TestTmp(), "/cache/dcfs.db")}));
    ASSERT_THAT(ReadAll(), IsOk());
    ASSERT_THAT(Change(name), IsOk());
    // Without the kernel's caches dcfs answers from its own.
    ASSERT_THAT(DropCaches(src), IsOk());
    ASSERT_THAT(ReadAll(), IsOk());
    ASSERT_THAT(CompareTrees(src, kMnt), IsOk());
    ASSERT_THAT(mount->Unmount(), IsOk());
  }
}

}  // namespace
}  // namespace dcfs
