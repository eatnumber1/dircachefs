// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The spin-ups that `dcfs stats` reports, against the disk's own counters
// (russ, 2026-12-26: "We already have exact spinup counts in our tests which
// we can use to validate that the estimator being built is correct.").
//
// The same steps run twice over the same tree, each a day after the one before
// it: through a dcfs mount, and on its source's filesystem alone. A disk that
// sleeps after any of the report's times is asleep at each step, so the steps
// in which its counters moved are its spin-ups, exactly. The first run gives
// those with dcfs, which the report must say, and the second those without,
// which the report says of the first run without having seen the second.
//
// The clock is set forward, never waited for (spinup_actions.h, StepClock).
// The source is mounted noatime: elsewhere a listing that the kernel answers
// from memory may write a time without dcfs, which the report leaves out
// (docs/limitations.md).

#include <bits/time.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/spinup_actions.h"
#include "test/qemu/guest/spinup_disk.h"
#include "test/qemu/guest/spinup_ratchet_judge.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Not;

constexpr std::string_view kSource = "/src";
constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kProgram = "/tmp/dcfs";
constexpr std::string_view kReport = "/tmp/avoided.prom";
constexpr std::string_view kSpinups = "dcfs_estimated_disk_spinups_total";
constexpr std::string_view kAsleep = "dcfs_estimated_disk_sleep_seconds_total";
// The report's spin-down times, in minutes.
constexpr std::array<int, 5> kSpindowns = {5, 10, 20, 30, 60};

// The filesystem of the source, the test's argument.
std::string SourceFs() {
  constexpr std::string_view kFlag = "--fs=";
  for (const std::string &word : ::testing::internal::GetArgvs()) {
    if (word.starts_with(kFlag)) return word.substr(kFlag.size());
  }
  return "ext4";
}

absl::Time Now() {
  absl::StatusOr<struct timespec> now = syscalls::clock_gettime(CLOCK_REALTIME);
  EXPECT_THAT(now, IsOk());
  return now.ok() ? absl::TimeFromTimespec(*now) : absl::InfinitePast();
}

// How far time has gone but for the steps of the clock.
absl::StatusOr<absl::Duration> Elapsed() {
  ASSIGN_OR_RETURN(struct timespec now,
                   syscalls::clock_gettime(CLOCK_MONOTONIC));
  return absl::DurationFromTimespec(now);
}

// One run of the steps below a directory, and what the disk did in it.
class History {
 public:
  History(BackingDisk &disk, std::string_view root)
      : disk_(disk), root_(root), last_use_(Now()) {}

  // One step: a day on, `action`, and what it left to write, if it `writes`.
  // `cold`: the kernel has forgotten everything.
  absl::Status Step(std::string_view what, bool cold, bool writes,
                    absl::FunctionRef<absl::Status()> action);
  absl::Status Steps(std::string_view prefix);

  int spinups() const { return spinups_; }
  // How long a disk slept until now that spins down after `spindown`.
  absl::Duration Asleep(absl::Duration spindown) const {
    absl::Duration asleep;
    for (absl::Duration quiet : quiet_) asleep += quiet - spindown;
    return asleep + (Now() - last_use_ - spindown);
  }

 private:
  // A request that uses no disk, for the daemon to look at the counters after
  // what came before it.
  absl::Status Request() const { return syscalls::statfs(root_).status(); }

  BackingDisk &disk_;
  std::string root_;
  int spinups_ = 0;
  // Between a step that used the disk and the next.
  std::vector<absl::Duration> quiet_;
  absl::Time last_use_;
};

absl::Status History::Step(std::string_view what, bool cold, bool writes,
                           absl::FunctionRef<absl::Status()> action) {
  if (cold) RETURN_IF_ERROR(DropCaches(true));
  // The daemon ends its work on a request before it takes the next, so the
  // first one's look at the counters is over before the clock moves.
  RETURN_IF_ERROR(Request());
  RETURN_IF_ERROR(Request());
  // The daemon's sync timer may come as the clock moves, before the action.
  ASSIGN_OR_RETURN(Seen before, disk_.Read());
  RETURN_IF_ERROR(StepClock());
  absl::Time start = Now();
  RETURN_IF_ERROR(action());
  if (writes) RETURN_IF_ERROR(disk_.Quiesce());
  RETURN_IF_ERROR(Request());
  ASSIGN_OR_RETURN(Seen after, disk_.Read());
  absl::PrintF("AVOIDED-SPINUPS %s, %s: %s\n", root_, what,
               before == after ? "asleep" : Minus(after, before).Words());
  if (before == after) return absl::OkStatus();
  ++spinups_;
  quiet_.push_back(start - last_use_);
  last_use_ = Now();
  return absl::OkStatus();
}

absl::Status History::Steps(std::string_view prefix) {
  auto walk = [this] { return Walk(root_); };
  RETURN_IF_ERROR(Step("first walk", true, false, walk));
  RETURN_IF_ERROR(Step("walk", true, false, walk));
  RETURN_IF_ERROR(Step("walk from the kernel's memory", false, false, walk));
  RETURN_IF_ERROR(Step("two walks", true, false, [&]() -> absl::Status {
    RETURN_IF_ERROR(walk());
    RETURN_IF_ERROR(DropCaches(true));
    return walk();
  }));
  RETURN_IF_ERROR(Step("burst", true, true,
                       [&] { return Burst(root_, prefix, kSmallBurstFiles); }));
  RETURN_IF_ERROR(Step("walk after the burst", true, false, walk));
  RETURN_IF_ERROR(Step("read a file", true, false, [this] {
    return ReadFileToString(absl::StrCat(root_, "/d1/f3")).status();
  }));
  RETURN_IF_ERROR(Step("no such name", true, false, [this]() -> absl::Status {
    absl::Status found =
        BackingFstatat(DirFd::kCwd, absl::StrCat(root_, "/d2/none"), 0)
            .status();
    if (StatusToErrno(found) == ENOENT) return absl::OkStatus();
    return InternalErrorBuilder() << "d2/none: " << found;
  }));
  return Step("last walk", true, false, walk);
}

// Runs `dcfs stats`; `report` is what it printed.
absl::Status Ask(std::string &report) {
  RETURN_IF_ERROR(
      RunCommand({"/bin/sh", "-c",
                  absl::StrCat(kProgram, " stats ", kMnt,
                               " --format=prometheus >", kReport)}));
  ASSIGN_OR_RETURN(report, ReadFileToString(kReport));
  return absl::OkStatus();
}

// The value of `metric` in `report`.
absl::StatusOr<int64_t> Reported(std::string_view report,
                                 std::string_view metric, int minutes,
                                 std::string_view labels) {
  std::string key =
      absl::StrCat(metric, "{mountpoint=\"", kMnt, "\",spindown_minutes=\"",
                   minutes, "\"", labels, "} ");
  for (std::string_view line : absl::StrSplit(report, '\n')) {
    int64_t value = 0;
    if (line.starts_with(key) &&
        absl::SimpleAtoi(line.substr(key.size()), &value)) {
      return value;
    }
  }
  return NotFoundErrorBuilder() << "no " << key << "in\n" << report;
}

TEST(AvoidedSpinupsTest, TheReportIsWhatTheDiskDid) {
  BackingDisk disk(SourceFs(), "noatime", "/dev/vdc", std::string(kSource));
  ASSERT_THAT(disk.Open(), IsOk());
  ASSERT_THAT(disk.Mount(), IsOk());
  ASSERT_THAT(Populate(kSource), IsOk());
  ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
  // The binary under the name that has the command.
  ASSERT_THAT(BackingSymlinkat(kDcfsBinary, DirFd::kCwd, kProgram), IsOk());
  ASSERT_THAT(Mkdir("/tmp/avoided-cache"), IsOk());
  ASSERT_THAT(disk.Quiesce(), IsOk());
  ASSERT_OK_AND_ASSIGN(absl::Duration started, Elapsed());
  // Each step sets the clock to a whole second. This one is so that the first
  // step of the run with dcfs takes off no part of a second from before it.
  ASSERT_THAT(StepClock(), IsOk());

  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> mount,
      StartDcfsMount({.source = std::string(kSource),
                      .mountpoint = std::string(kMnt),
                      .cache_db = "/tmp/avoided-cache/dcfs.db"}));
  History with(disk, kMnt);
  ASSERT_THAT(with.Steps("b"), IsOk());
  // Asking a day on, with nothing in the kernel's memory, uses no disk.
  int before_asking = with.spinups();
  std::string report;
  ASSERT_THAT(
      with.Step("dcfs stats", true, false, [&report] { return Ask(report); }),
      IsOk());
  EXPECT_EQ(with.spinups(), before_asking);
  // A report that could not be written whole is no success.
  EXPECT_THAT(
      RunCommand({"/bin/sh", "-c",
                  absl::StrCat(kProgram, " stats ", kMnt, " >/dev/full")}),
      Not(IsOk()));
  std::array<absl::Duration, kSpindowns.size()> asleep_with;
  for (size_t which = 0; which < kSpindowns.size(); ++which) {
    asleep_with[which] = with.Asleep(absl::Minutes(kSpindowns[which]));
  }
  ASSERT_THAT(mount->Unmount(), IsOk());

  ASSERT_THAT(disk.Quiesce(), IsOk());
  History without(disk, kSource);
  ASSERT_THAT(without.Steps("c"), IsOk());
  ASSERT_THAT(
      without.Step("nothing", true, false, [] { return absl::OkStatus(); }),
      IsOk());

  std::array<absl::Duration, kSpindowns.size()> asleep_without;
  for (size_t which = 0; which < kSpindowns.size(); ++which) {
    asleep_without[which] = without.Asleep(absl::Minutes(kSpindowns[which]));
  }

  // The steps are not all as long in both runs, and the report has whole
  // seconds.
  ASSERT_OK_AND_ASSIGN(absl::Duration ended, Elapsed());
  double slack = absl::ToDoubleSeconds(ended - started) + 1;
  for (size_t which = 0; which < kSpindowns.size(); ++which) {
    int minutes = kSpindowns[which];
    SCOPED_TRACE(absl::StrCat(minutes, " minutes\n", report));
    constexpr std::string_view kWith = ",history=\"with_dcfs\"";
    constexpr std::string_view kWithout = ",history=\"without_dcfs\"";
    EXPECT_THAT(Reported(report, kSpinups, minutes, kWith),
                IsOkAndHolds(with.spinups()));
    EXPECT_THAT(Reported(report, kSpinups, minutes, kWithout),
                IsOkAndHolds(without.spinups()));
    EXPECT_THAT(
        Reported(report, "dcfs_quiet_times_left_out_total", minutes, ""),
        IsOkAndHolds(0));
    ASSERT_OK_AND_ASSIGN(int64_t asleep,
                         Reported(report, kAsleep, minutes, kWith));
    // lower bound: the slack grows with the time that the runs took.
    EXPECT_NEAR(static_cast<double>(asleep),
                absl::ToDoubleSeconds(asleep_with[which]), slack);
    ASSERT_OK_AND_ASSIGN(asleep, Reported(report, kAsleep, minutes, kWithout));
    // lower bound: the slack grows with the time that the runs took.
    EXPECT_NEAR(static_cast<double>(asleep),
                absl::ToDoubleSeconds(asleep_without[which]), slack);
  }
  // There is something to report.
  EXPECT_LT(with.spinups(), without.spinups());
}

}  // namespace
}  // namespace dcfs
