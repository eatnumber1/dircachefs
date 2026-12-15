// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The recorder's sched_switch filter (test/qemu/guest/flight_recorder.h,
// FlightSchedSwitchFilter) must keep the kill test's hung task's switch
// whatever runs next (the kill test lost it when khvcd, or the recorder itself,
// ran next), and drop every other switch to or from khvcd or the recorder: a
// busy task's switch to khvcd would wake the recorder, whose write wakes khvcd
// again, for as long as the task runs.
#include <sys/types.h>

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/flight_filter_eval.h"
#include "test/qemu/guest/flight_recorder.h"

namespace dcfs::testonly {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Not;

constexpr pid_t kRecorder = 70;
constexpr int kHungPid = 90;
constexpr int kKhvcdPid = 30;
constexpr int kBusyPid = 91;

std::string Filter() { return FlightSchedSwitchFilter(kRecorder); }

TEST(FlightFilterTest, KeepsTheHungTasksSwitchToTheConsoleDriver) {
  SwitchFields event = {.prev_pid = kHungPid,
                        .next_pid = kKhvcdPid,
                        .prev_comm = std::string(kFlightHungComm),
                        .next_comm = "khvcd"};
  EXPECT_THAT(FilterAdmits(Filter(), event), IsOkAndHolds(true));
}

TEST(FlightFilterTest, DropsABusyTasksSwitchToTheConsoleDriver) {
  SwitchFields event = {.prev_pid = kBusyPid,
                        .next_pid = kKhvcdPid,
                        .prev_comm = "run",
                        .next_comm = "khvcd"};
  EXPECT_THAT(FilterAdmits(Filter(), event), IsOkAndHolds(false));
}

TEST(FlightFilterTest, KeepsTheHungTasksSwitchToTheRecorder) {
  SwitchFields event = {.prev_pid = kHungPid,
                        .next_pid = kRecorder,
                        .prev_comm = std::string(kFlightHungComm),
                        .next_comm = "flight_recorder"};
  EXPECT_THAT(FilterAdmits(Filter(), event), IsOkAndHolds(true));
}

TEST(FlightFilterTest, KeepsAnOrdinarySwitch) {
  SwitchFields event = {.prev_pid = kHungPid,
                        .next_pid = kBusyPid,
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
  EXPECT_THAT(FilterAdmits("prev_prio == 3", event), Not(IsOk()));
  EXPECT_THAT(FilterAdmits("prev_pid == 1 &&", event), Not(IsOk()));
}

// The pids and comms of the events the grouping tests below use.
SwitchFields Event(int64_t prev_pid, int64_t next_pid,
                   std::string_view prev_comm) {
  return {.prev_pid = prev_pid,
          .next_pid = next_pid,
          .prev_comm = std::string(prev_comm),
          .next_comm = "next"};
}

TEST(FlightFilterTest, ParenthesesNestAsDeepAsTheTextGoes) {
  constexpr std::string_view kFilter = "((prev_pid == 1)) && next_pid == 2";
  EXPECT_THAT(FilterAdmits(kFilter, Event(1, 2, "x")), IsOkAndHolds(true));
  EXPECT_THAT(FilterAdmits(kFilter, Event(1, 3, "x")), IsOkAndHolds(false));
  EXPECT_THAT(FilterAdmits(kFilter, Event(3, 2, "x")), IsOkAndHolds(false));
}

TEST(FlightFilterTest, AParenthesizedOrIsOneTermOfTheAndAroundIt) {
  constexpr std::string_view kFilter =
      "(prev_pid == 1 || next_pid == 2) && prev_comm == \"x\"";
  EXPECT_THAT(FilterAdmits(kFilter, Event(1, 5, "x")), IsOkAndHolds(true));
  EXPECT_THAT(FilterAdmits(kFilter, Event(5, 2, "x")), IsOkAndHolds(true));
  EXPECT_THAT(FilterAdmits(kFilter, Event(1, 5, "y")), IsOkAndHolds(false));
  EXPECT_THAT(FilterAdmits(kFilter, Event(5, 5, "x")), IsOkAndHolds(false));
}

TEST(FlightFilterTest, AnUnclosedParenthesisExpectsOne) {
  EXPECT_THAT(FilterAdmits("(prev_pid == 1", Event(1, 2, "x")),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       "filter \"(prev_pid == 1\": expected ) at 14"));
}

TEST(FlightFilterTest, ACloseWithoutAnOpenIsTextAfterTheFilter) {
  EXPECT_THAT(FilterAdmits("prev_pid == 1)", Event(1, 2, "x")),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       "filter \"prev_pid == 1)\": text after the filter at "
                       "13"));
}

}  // namespace
}  // namespace dcfs::testonly
