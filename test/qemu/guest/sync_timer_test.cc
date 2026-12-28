// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The daemon's one timer (docs/rules/style/no-timers.md; russ, 2026-12-23:
// "Yes, I approve that one timer."): with the kernel's writeback at its own
// settings and no request at all, a change is synced 45 s after it, once the
// kernel has written it, and then nothing more comes. When it is set, and when
// not, is dcfs/dir_cache_fs_sync_test.cc's (SyncTimerTest); this is that the
// daemon has a real one, in a guest whose clock is virtual and jumps to the
// next event, so that the seconds cost none and the times are the same in each
// run.

#include <ctime>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/syscalls.h"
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

constexpr std::string_view kPeriod = "/proc/sys/vm/dirty_writeback_centisecs";
constexpr std::string_view kExpiry = "/proc/sys/vm/dirty_expire_centisecs";
constexpr std::string_view kMnt = "/mnt";

// How many sync points have cleared rows, by the daemon's log.
absl::StatusOr<int> SyncPoints(DaemonMount &mount) {
  ASSIGN_OR_RETURN(std::string log, mount.Log());
  std::vector<std::string_view> parts =
      absl::StrSplit(log, "sync point: cleared");
  return static_cast<int>(parts.size()) - 1;
}

TEST(SyncTimerTest, AChangeIsSyncedWithNoRequestAfterTheKernelsWriteback) {
  // The kernel's defaults, which guest/init's quiet kernel turns off. Put back
  // at the end.
  ASSERT_OK_AND_ASSIGN(std::string period, ReadFileToString(kPeriod));
  ASSERT_OK_AND_ASSIGN(std::string expiry, ReadFileToString(kExpiry));
  absl::Cleanup restore = [&period, &expiry] {
    EXPECT_THAT(WriteStringToFile(kPeriod, period), IsOk());
    EXPECT_THAT(WriteStringToFile(kExpiry, expiry), IsOk());
  };
  ASSERT_THAT(WriteStringToFile(kPeriod, "500"), IsOk());
  ASSERT_THAT(WriteStringToFile(kExpiry, "3000"), IsOk());
  std::string src = absl::StrCat(TestTmp(), "/src");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(Mkdir(absl::StrCat(TestTmp(), "/cache")), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> mount,
      StartDcfsMount({.source = src,
                      .mountpoint = std::string(kMnt),
                      .cache_db = absl::StrCat(TestTmp(), "/cache/dcfs.db"),
                      .flags = {"stderrthreshold=0"}}));
  ASSERT_THAT(Mkdir(absl::StrCat(kMnt, "/d")), IsOk());
  constexpr timespec kBefore = {.tv_sec = 40, .tv_nsec = 0};
  ASSERT_THAT(syscalls::nanosleep(kBefore), IsOk());
  EXPECT_THAT(SyncPoints(*mount), IsOkAndHolds(0));
  constexpr timespec kPast = {.tv_sec = 10, .tv_nsec = 0};
  ASSERT_THAT(syscalls::nanosleep(kPast), IsOk());
  EXPECT_THAT(SyncPoints(*mount), IsOkAndHolds(1));
  // (Many times 45 s; each second costs the guest's own sampler some.)
  constexpr timespec kLong = {.tv_sec = 1'000, .tv_nsec = 0};
  ASSERT_THAT(syscalls::nanosleep(kLong), IsOk());
  EXPECT_THAT(SyncPoints(*mount), IsOkAndHolds(1));
  ASSERT_THAT(mount->Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
