// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// dcfs started chrooted at a directory that is no mount's root serves its
// SOURCE (russ, 2026-12-15, on the chroot case: "Support it"). Its clone of
// SOURCE is made from its new mount namespace's real root, where "/" is a
// mount's root (CloneSource), and it goes back to its chroot
// before it mounts.

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/elf_interpreter.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

// Whether this build links the daemon dynamically (test/qemu/BUILD.bazel
// sets what dcfs/BUILD.bazel's :main_static selects on).
#ifdef DCFS_DAEMON_IS_DYNAMIC
constexpr bool kDaemonIsDynamic = true;
#else
constexpr bool kDaemonIsDynamic = false;
#endif

// The root, on the guest's disk, holds what the daemon needs as it sees it:
// its binary at kDcfsBinary, /proc and /dev (mounted here), its lock
// directory's parent /run, and /src, /mnt and /cache. A fully static daemon
// (the plain build) needs nothing else: the root holds nothing but it. A
// sanitizer build is linked dynamically (dcfs/BUILD.bazel, :main_static), so
// its loader and libraries, which the guest keeps in /usr (with /lib and
// /lib64 linked to it), are bound into the root too, and only then.
TEST(ChrootedDaemonTest, ADaemonChrootedAtAPlainDirectoryServes) {
  std::string root = absl::StrCat(TestTmp(), "/root");
  for (std::string_view dir : {"", "/test", "/test/data", "/proc", "/dev",
                               "/run", "/src", "/mnt", "/cache"}) {
    ASSERT_THAT(Mkdir(absl::StrCat(root, dir)), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::string binary, ReadFileToString(kDcfsBinary));
  ASSERT_OK_AND_ASSIGN(bool dynamic, HasInterpreter(binary));
  // The daemon is what its build says: a plain build whose daemon stopped
  // being static fails here instead of quietly getting a /usr.
  ASSERT_EQ(dynamic, kDaemonIsDynamic);
  std::string copy = absl::StrCat(root, kDcfsBinary);
  ASSERT_THAT(WriteFile(copy, binary), IsOk());
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), copy, 0755, 0), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(root, "/src/file"), "served"), IsOk());
  std::vector<std::string> mounted;
  absl::Cleanup unmount = [&mounted] {
    for (const std::string &dir : mounted) {
      EXPECT_THAT(BackingUmount2(dir, MNT_DETACH), IsOk());
    }
  };
  ASSERT_THAT(
      BackingMount("proc", absl::StrCat(root, "/proc"), "proc", 0, nullptr),
      IsOk());
  mounted.push_back(absl::StrCat(root, "/proc"));
  ASSERT_THAT(BackingMount("/dev", absl::StrCat(root, "/dev"), nullptr,
                           MS_BIND | MS_REC, nullptr),
              IsOk());
  mounted.push_back(absl::StrCat(root, "/dev"));
  if (dynamic) {
    ASSERT_THAT(Mkdir(absl::StrCat(root, "/usr")), IsOk());
    ASSERT_THAT(BackingMount("/usr", absl::StrCat(root, "/usr"), nullptr,
                             MS_BIND | MS_REC, nullptr),
                IsOk());
    mounted.push_back(absl::StrCat(root, "/usr"));
    for (std::string_view lib : {"/lib", "/lib64"}) {
      ASSERT_THAT(BackingSymlinkat(absl::StrCat("usr", lib), DirFd::Cwd(),
                                   absl::StrCat(root, lib)),
                  IsOk());
    }
  }

  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DcfsMount> mount,
      DcfsMount::Start({.source = absl::StrCat(root, "/src"),
                        .mountpoint = absl::StrCat(root, "/mnt"),
                        .cache_db = absl::StrCat(root, "/cache/dcfs.db"),
                        .root = root}));
  EXPECT_THAT(ReadFileToString(absl::StrCat(root, "/mnt/file")),
              IsOkAndHolds("served"));
  ASSERT_THAT(WriteFile(absl::StrCat(root, "/mnt/made"), "made"), IsOk());
  EXPECT_THAT(ReadFileToString(absl::StrCat(root, "/src/made")),
              IsOkAndHolds("made"));
  EXPECT_THAT(mount->Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
