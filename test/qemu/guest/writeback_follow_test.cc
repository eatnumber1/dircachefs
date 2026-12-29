// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// dcfs's sync points follow the kernel's writeback settings, changed while it
// runs (row F1062; docs/rules/design/dirty-row-no-sooner.md): a write to
// /proc/sys/vm/dirty_expire_centisecs or dirty_writeback_centisecs queues an
// IN_MODIFY on dcfs's watch by the time it returns (fs/read_write.c:vfs_write,
// fsnotify_modify, Linux v7.3-rc7), and dcfs serves the watch before the next
// request (SessionLoop's extras), so the request the test makes next is
// decided on the new values. Each step waits for nothing but its own request:
// a statfs(2) of the mount, which the kernel always sends to dcfs
// (fs/fuse/inode.c:fuse_statfs), and which comes after every request before
// it (dcfs serves one at a time). The evidence is dcfs's own: its INFO line
// for each sync point that ran its backing half ("sync point: cleared").

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::HasSubstr;
using ::testing::Not;

constexpr std::string_view kPeriod = "/proc/sys/vm/dirty_writeback_centisecs";
constexpr std::string_view kExpiry = "/proc/sys/vm/dirty_expire_centisecs";
// guest/init made /mnt.
constexpr std::string_view kMnt = "/mnt";
// What dcfs logs at INFO for a sync point that ran its backing half
// (SyncBacking).
constexpr std::string_view kSyncLine = "sync point: cleared";

// How many sync points that ran their backing half the daemon's log shows.
absl::StatusOr<int> SyncPoints(DaemonMount &mount) {
  ASSIGN_OR_RETURN(std::string log, mount.Log());
  int count = 0;
  for (size_t at = log.find(kSyncLine); at != std::string::npos;
       at = log.find(kSyncLine, at + 1)) {
    ++count;
  }
  return count;
}

// A request through the mount, the one the test's decision is made at, and
// enough more for a sync point after it to have ended: dcfs does one step of it
// after each, and at most two directories are dirty here.
absl::Status Request() {
  constexpr int kSteps = 4;
  for (int i = 0; i <= kSteps; ++i) {
    RETURN_IF_ERROR(syscalls::statfs(kMnt).status());
  }
  return absl::OkStatus();
}

TEST(WritebackFollowTest, TheSyncPointsFollowTheKernelsSettingsAsTheyChange) {
  // The quiet kernel's (test/qemu/README.md, "A quiet kernel"): periodic
  // writeback off, an expiry of a day. Put back at the end.
  std::vector<std::pair<std::string_view, std::string>> saved;
  for (std::string_view path : {kPeriod, kExpiry}) {
    ASSERT_OK_AND_ASSIGN(std::string value, ReadFileToString(path));
    saved.emplace_back(path, std::move(value));
  }
  absl::Cleanup restore = [&saved] {
    for (const auto &[path, value] : saved) {
      EXPECT_THAT(WriteStringToFile(path, value), IsOk()) << path;
    }
  };
  ASSERT_THAT(WriteStringToFile(kPeriod, "0"), IsOk());
  ASSERT_THAT(WriteStringToFile(kExpiry, "8640000"), IsOk());
  std::string src = absl::StrCat(TestTmp(), "/src");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(Mkdir(absl::StrCat(TestTmp(), "/cache")), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> mount,
      StartDcfsMount({.source = src,
                      .mountpoint = std::string(kMnt),
                      .cache_db = absl::StrCat(TestTmp(), "/cache/dcfs.db"),
                      .flags = {"stderrthreshold=0"}}));

  // A mutation's row, younger than the day: no sync point, periodic or not.
  ASSERT_THAT(Mkdir(absl::StrCat(kMnt, "/d")), IsOk());
  ASSERT_THAT(Request(), IsOk());
  EXPECT_THAT(SyncPoints(*mount), IsOkAndHolds(0))
      << "the row is younger than the expiry";

  // The expiry lowered to zero: the next request finds the row past it, and
  // with no period (writeback off) runs a sync point for it.
  ASSERT_THAT(WriteStringToFile(kExpiry, "0"), IsOk());
  ASSERT_THAT(Request(), IsOk());
  EXPECT_THAT(SyncPoints(*mount), IsOkAndHolds(1))
      << "the row past the new expiry";

  // A period of an hour: a row past the expiry waits for it. An hour has not
  // passed since the last sync point.
  ASSERT_THAT(WriteStringToFile(kPeriod, "360000"), IsOk());
  ASSERT_THAT(Mkdir(absl::StrCat(kMnt, "/e")), IsOk());
  ASSERT_THAT(Request(), IsOk());
  EXPECT_THAT(SyncPoints(*mount), IsOkAndHolds(1)) << "within the new period";

  // The real-time clock, the one dcfs reads (FileClockNow), an hour on: the
  // next request runs the periodic sync point. No sleep: the clock is set.
  ASSERT_THAT(RunCommand({"/bin/sh", "-c",
                          "date -s \"@$(($(date +%s) + 3601))\" >/dev/null"}),
              IsOk());
  ASSERT_THAT(Request(), IsOk());
  EXPECT_THAT(SyncPoints(*mount), IsOkAndHolds(2)) << "a period after the last";

  // Periodic writeback off again: no period, the row past the expiry of zero
  // drives its sync point at once.
  ASSERT_THAT(WriteStringToFile(kPeriod, "0"), IsOk());
  ASSERT_THAT(Mkdir(absl::StrCat(kMnt, "/f")), IsOk());
  ASSERT_THAT(Request(), IsOk());
  EXPECT_THAT(SyncPoints(*mount), IsOkAndHolds(3))
      << "no period: the row's own";

  ASSERT_OK_AND_ASSIGN(std::string log, mount->Log());
  // WritebackWatch's INFO line for each change it read.
  EXPECT_THAT(log, HasSubstr("vm.dirty_expire_centisecs: 0 (was 24h)"));
  EXPECT_THAT(log, HasSubstr("vm.dirty_writeback_centisecs: 1h (was 0)"));
  EXPECT_THAT(log, HasSubstr("vm.dirty_writeback_centisecs: 0 (was 1h)"));
  ASSERT_THAT(mount->Unmount(), IsOk());
}

// A setting dcfs cannot read refuses the start: its sync points would follow
// nothing (docs/rules/design/root-required.md: dcfs requires its /proc).
// /proc/sys/vm/compact_memory is write-only (mode 0200), and a sysctl's
// permission check refuses root a read its mode does not grant
// (fs/proc/proc_sysctl.c:test_perm, Linux v7.3-rc7): bound over
// dirty_expire_centisecs, it is that setting, unreadable.
TEST(WritebackFollowTest, AnUnreadableSettingRefusesTheStart) {
  ASSERT_THAT(RunCommand({"/bin/mount", "--bind", "/proc/sys/vm/compact_memory",
                          std::string(kExpiry)}),
              IsOk());
  absl::Cleanup unbind = [] {
    EXPECT_THAT(RunCommand({"/bin/umount", std::string(kExpiry)}), IsOk());
  };
  std::string src = absl::StrCat(TestTmp(), "/refused");
  ASSERT_THAT(Mkdir(src), IsOk());
  absl::StatusOr<std::unique_ptr<DaemonMount>> mount =
      StartDcfsMount({.source = src,
                      .mountpoint = std::string(kMnt),
                      .cache_db = absl::StrCat(TestTmp(), "/refused.db")});
  EXPECT_THAT(mount.status(), Not(IsOk()));
  EXPECT_THAT(mount.status().ToString(), HasSubstr("dirty_expire_centisecs"));
}

}  // namespace
}  // namespace dcfs
