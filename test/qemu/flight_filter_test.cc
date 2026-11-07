// SPDX-License-Identifier: MIT
// The recorder's sched_switch filter (test/qemu/guest/flight_recorder.h,
// FlightSchedSwitchFilter) must keep the switch that ends a task's run when
// the console driver's thread runs next, and drop the recorder's own switches
// and the idle task's wake of the console driver (S1.2e: the kill test lost
// its hung task's last switch in 2 to 6 runs in 100, when khvcd ran next).
#include <sys/types.h>

#include <string>

#include "absl/status/status_matchers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/flight_filter_eval.h"
#include "test/qemu/guest/flight_recorder.h"

namespace dcfs::testonly {
namespace {

using ::absl_testing::IsOkAndHolds;

constexpr pid_t kRecorder = 70;
constexpr int kHungPid = 90;
constexpr int kKhvcdPid = 30;

std::string Filter() { return FlightSchedSwitchFilter(kRecorder); }

TEST(FlightFilterTest, KeepsTheHungTasksSwitchToTheConsoleDriver) {
  SwitchFields event = {.prev_pid = kHungPid,
                        .next_pid = kKhvcdPid,
                        .prev_comm = std::string(kFlightHungComm),
                        .next_comm = "khvcd"};
  EXPECT_THAT(FilterAdmits(Filter(), event), IsOkAndHolds(true));
}

TEST(FlightFilterTest, KeepsAnOrdinarySwitch) {
  SwitchFields event = {.prev_pid = kHungPid,
                        .next_pid = 91,
                        .prev_comm = std::string(kFlightHungComm),
                        .next_comm = "run"};
  EXPECT_THAT(FilterAdmits(Filter(), event), IsOkAndHolds(true));
}

TEST(FlightFilterTest, DropsTheRecordersOwnSwitches) {
  SwitchFields to_recorder = {.prev_pid = kHungPid,
                              .next_pid = kRecorder,
                              .prev_comm = "run",
                              .next_comm = "flight_recorder"};
  SwitchFields from_recorder = {.prev_pid = kRecorder,
                                .next_pid = kHungPid,
                                .prev_comm = "flight_recorder",
                                .next_comm = "run"};
  EXPECT_THAT(FilterAdmits(Filter(), to_recorder), IsOkAndHolds(false));
  EXPECT_THAT(FilterAdmits(Filter(), from_recorder), IsOkAndHolds(false));
}

TEST(FlightFilterTest, DropsTheIdleTasksWakeOfTheConsoleDriver) {
  SwitchFields wake = {.prev_pid = 0,
                       .next_pid = kKhvcdPid,
                       .prev_comm = "swapper/0",
                       .next_comm = "khvcd"};
  EXPECT_THAT(FilterAdmits(Filter(), wake), IsOkAndHolds(false));
}

TEST(FlightFilterTest, DropsTheConsoleDriversOwnSwitchOut) {
  SwitchFields out = {.prev_pid = kKhvcdPid,
                      .next_pid = 0,
                      .prev_comm = "khvcd",
                      .next_comm = "swapper/0"};
  EXPECT_THAT(FilterAdmits(Filter(), out), IsOkAndHolds(false));
}

TEST(FlightFilterTest, RefusesAFilterItDoesNotKnow) {
  SwitchFields event;
  EXPECT_FALSE(FilterAdmits("prev_prio == 3", event).ok());
  EXPECT_FALSE(FilterAdmits("prev_pid == 1 &&", event).ok());
}

}  // namespace
}  // namespace dcfs::testonly
