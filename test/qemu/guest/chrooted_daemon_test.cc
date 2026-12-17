// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// dcfs started chrooted at a directory that is no mount's root serves its
// SOURCE (russ, 2026-12-15, on the chroot case: "Support it"). Its clone of
// SOURCE is made from its new mount namespace's real root, where "/" is a
// mount's root (backing::CloneSource), and it goes back to its chroot
// before it mounts.

#include <memory>
#include <string>
#include <string_view>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

// The root, on the guest's disk, holds what the daemon needs as it sees it:
// its binary at kDcfsBinary, /proc and /dev (mounted here), its lock
// directory's parent /run, and /src, /mnt and /cache.
TEST(ChrootedDaemonTest, ADaemonChrootedAtAPlainDirectoryServes) {
  std::string root = absl::StrCat(TestTmp(), "/root");
  for (std::string_view dir : {"", "/test", "/test/data", "/proc", "/dev",
                               "/run", "/src", "/mnt", "/cache"}) {
    ASSERT_THAT(Mkdir(absl::StrCat(root, dir)), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::string binary, ReadFileToString(kDcfsBinary));
  std::string copy = absl::StrCat(root, kDcfsBinary);
  ASSERT_THAT(WriteFile(copy, binary), IsOk());
  ASSERT_THAT(backing::BackingFchmodat(DirFd::Cwd(), copy, 0755, 0), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(root, "/src/file"), "served"), IsOk());
  ASSERT_THAT(backing::BackingMount("proc", absl::StrCat(root, "/proc"), "proc",
                                    0, nullptr),
              IsOk());
  ASSERT_THAT(backing::BackingMount("/dev", absl::StrCat(root, "/dev"), nullptr,
                                    MS_BIND | MS_REC, nullptr),
              IsOk());
  absl::Cleanup unmount = [&root] {
    for (std::string_view dir : {"/dev", "/proc"}) {
      EXPECT_THAT(backing::BackingUmount2(absl::StrCat(root, dir), MNT_DETACH),
                  IsOk());
    }
  };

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
