// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The LTP lock cases (F1131) against dcfs: every case binary the BUILD
// ships at /test/data (the 29 lock cases of the MAP table that
// third_party/ltp/BUILD.ltp builds; what each asserts is the MAP in
// third_party/ltp/README.md) runs once, in its own directory on the dcfs
// mount, and reports one line: "ltp: NAME pass|fail|skip SECONDS", SECONDS
// the guest's CLOCK_MONOTONIC time around the run.
//
// The verdicts are recorded, never judged (F1131's catalogue is the
// foreman's to make): an LTP failure is a line in this log. The test itself
// fails only on a harness of its own that is broken -- no dcfs mount, a case
// binary missing or not executable in the guest (the same absence
// //test/qemu:ltp_locks_initramfs_test fails on from the built initramfs),
// a case that could not be run, or one that produced no verdict.

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/ltp.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// Where guest/init puts a unit test's data files (qemu_cc_test's data=): the
// case binaries, and -- dcfs = True -- the dcfs binary beside them.
constexpr char kDataDir[] = "/test/data";

// How the run went, one line of the summary each.
struct CaseCounts {
  int pass = 0;
  int fail = 0;
  int skip = 0;
  double seconds = 0.0;
};

CaseCounts Count(const absl::btree_map<std::string, LtpResult> &results) {
  CaseCounts counts;
  for (const auto &[name, result] : results) {
    counts.seconds += result.seconds;
    switch (result.verdict) {
      case LtpVerdict::kPass:
        ++counts.pass;
        break;
      case LtpVerdict::kFail:
        ++counts.fail;
        break;
      case LtpVerdict::kSkip:
        ++counts.skip;
        break;
    }
  }
  return counts;
}

// Every lock case, once, through the mount, then the summary (copied from
// docs/plan/notes/F1131/captures/ltp-guest-green-at-949f4039c.log):
//
//   ltp: SUMMARY cases=29 pass=28 fail=1 skip=0 seconds=24.6
TEST(LtpLocks, EveryLockCaseRunsOnceOnTheDcfsMount) {
  // The source directory on the guest's ext4 disk (guest/init mounts the
  // first disks= entry, vdb, at TEST_TMPDIR), the cache database on tmpfs
  // and the mount point, as DcfsMountTest's NewSpec makes them
  // (test/qemu/guest/guest_test.cc).
  MountSpec spec = {.source = absl::StrCat(TestTmp(), "/ltp-src"),
                    .mountpoint = "/mnt/ltp-locks",
                    .cache_db = "/tmp/ltp-locks-cache/db"};
  ASSERT_THAT(Mkdir(spec.source), IsOk());
  ASSERT_THAT(Mkdir(spec.mountpoint), IsOk());
  ASSERT_THAT(Mkdir("/tmp/ltp-locks-cache"), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartDcfsMount(spec));

  ASSERT_OK_AND_ASSIGN(std::vector<std::string> cases, LtpLockCases(kDataDir));
  ASSERT_OK_AND_ASSIGN(auto results, RunLtp(kDataDir, cases, spec.mountpoint));
  CaseCounts counts = Count(results);
  absl::PrintF("ltp: SUMMARY cases=%d pass=%d fail=%d skip=%d seconds=%.1f\n",
               cases.size(), counts.pass, counts.fail, counts.skip,
               counts.seconds);

  // What dcfs logged for the whole run: its out-of-band warnings (backing.cc's
  // ReconcileAttrs and VerifyBackingIdentity) would each be a false positive
  // of its own detection -- nothing here reaches the backing file system
  // except through the mount. Recorded with the verdicts, not judged.
  if (absl::StatusOr<std::string> daemon_log = mount->Log(); daemon_log.ok()) {
    int out_of_band = 0;
    for (std::string_view line : absl::StrSplit(*daemon_log, '\n')) {
      if (absl::StrContains(line, "out-of-band")) ++out_of_band;
    }
    absl::PrintF("ltp: dcfs out-of-band warnings: %d\n", out_of_band);
  } else {
    absl::PrintF("ltp: dcfs log unreadable: %s\n",
                 daemon_log.status().ToString());
  }
  EXPECT_THAT(mount->Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
