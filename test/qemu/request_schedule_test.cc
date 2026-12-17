// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/request_schedule.h"

#include <cstdint>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr std::uint64_t kNever = 9;
constexpr int kThreeRequests = 3;

TEST(RequestScheduleTest, NoRulesBlockNothing) {
  ASSERT_OK_AND_ASSIGN(RequestSchedule schedule, RequestSchedule::Parse(""));
  EXPECT_EQ(schedule.Submit(), 0);
  EXPECT_EQ(schedule.Submit(), 1);
  EXPECT_FALSE(schedule.Blocked(0));
  EXPECT_FALSE(schedule.Blocked(1));
  EXPECT_THAT(schedule.Unfinished(), IsEmpty());
}

TEST(RequestScheduleTest, OnlyCompletionsARuleNamesFirstAreRemembered) {
  ASSERT_OK_AND_ASSIGN(RequestSchedule none, RequestSchedule::Parse(""));
  for (std::uint64_t i = 0; i < kThreeRequests; ++i) {
    none.Submit();
    EXPECT_THAT(none.Complete(i), IsOk());
  }
  EXPECT_EQ(none.TrackedCompletions(), 0u);

  ASSERT_OK_AND_ASSIGN(RequestSchedule some,
                       RequestSchedule::Parse("order 1 before 2"));
  for (std::uint64_t i = 0; i < kThreeRequests; ++i) {
    some.Submit();
    EXPECT_THAT(some.Complete(i), IsOk());
  }
  EXPECT_EQ(some.TrackedCompletions(), 1u);
  EXPECT_FALSE(some.Blocked(2));
}

TEST(RequestScheduleTest, ARuleBlocksTheLaterRequestUntilTheEarlierCompletes) {
  ASSERT_OK_AND_ASSIGN(RequestSchedule schedule,
                       RequestSchedule::Parse("order 1 before 0"));
  schedule.Submit();
  schedule.Submit();
  EXPECT_TRUE(schedule.Blocked(0));
  EXPECT_FALSE(schedule.Blocked(1));
  std::vector<std::uint64_t> released;
  schedule.Defer(0, [log = &released] {
    log->push_back(0);
    return absl::OkStatus();
  });
  EXPECT_THAT(schedule.Complete(1), IsOk());
  EXPECT_THAT(released, ElementsAre(0));
  EXPECT_FALSE(schedule.Blocked(0));
  EXPECT_THAT(schedule.Unfinished(), IsEmpty());
}

TEST(RequestScheduleTest, ARequestWaitsForEveryRequestNamedBeforeIt) {
  ASSERT_OK_AND_ASSIGN(RequestSchedule schedule,
                       RequestSchedule::Parse("order 1 before 0;order 2 before "
                                              "0 # both first\n\n"));
  for (int i = 0; i < kThreeRequests; ++i) schedule.Submit();
  int released = 0;
  schedule.Defer(0, [count = &released] {
    ++*count;
    return absl::OkStatus();
  });
  EXPECT_THAT(schedule.Complete(1), IsOk());
  EXPECT_EQ(released, 0);
  EXPECT_THAT(schedule.Complete(2), IsOk());
  EXPECT_EQ(released, 1);
}

TEST(RequestScheduleTest, ARuleWhoseFirstRequestIsNeverSubmittedIsUnfinished) {
  ASSERT_OK_AND_ASSIGN(RequestSchedule schedule,
                       RequestSchedule::Parse("order 9 before 0"));
  schedule.Submit();
  schedule.Defer(0, [] { return absl::OkStatus(); });
  EXPECT_THAT(schedule.Unfinished(),
              ElementsAre(HasSubstr("request 0 waits for request 9, which was "
                                    "never submitted")));
}

TEST(RequestScheduleTest, ARuleWhoseFirstRequestNeverCompletesIsUnfinished) {
  ASSERT_OK_AND_ASSIGN(RequestSchedule schedule,
                       RequestSchedule::Parse("order 1 before 0"));
  schedule.Submit();
  schedule.Submit();
  schedule.Defer(0, [] { return absl::OkStatus(); });
  EXPECT_THAT(schedule.Unfinished(),
              ElementsAre(HasSubstr("request 0 waits for request 1, which has "
                                    "not completed")));
}

TEST(RequestScheduleTest, ARuleNamingARequestNeverSubmittedAtAllHolds) {
  ASSERT_OK_AND_ASSIGN(RequestSchedule schedule,
                       RequestSchedule::Parse("order 0 before 9"));
  schedule.Submit();
  EXPECT_THAT(schedule.Complete(0), IsOk());
  EXPECT_THAT(schedule.Unfinished(), IsEmpty());
  EXPECT_FALSE(schedule.Blocked(0));
  EXPECT_FALSE(schedule.Blocked(kNever));
}

TEST(RequestScheduleTest, AnErrorOfAReleaseIsReturned) {
  ASSERT_OK_AND_ASSIGN(RequestSchedule schedule,
                       RequestSchedule::Parse("order 1 before 0"));
  schedule.Submit();
  schedule.Submit();
  schedule.Defer(0, [] { return absl::InternalError("release failed"); });
  EXPECT_THAT(schedule.Complete(1),
              StatusIs(absl::StatusCode::kInternal, "release failed"));
}

TEST(RequestScheduleTest, RulesThatCanNeverHoldAreRefused) {
  EXPECT_THAT(
      RequestSchedule::Parse("order 3 before 3"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("before itself")));
  EXPECT_THAT(RequestSchedule::Parse("order 1 before 2\norder 2 before 1"),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("cycle")));
  EXPECT_THAT(RequestSchedule::Parse(
                  "order 1 before 2;order 2 before 3;order 3 before 1"),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("cycle")));
}

TEST(RequestScheduleTest, RulesOfAnotherShapeAreRefused) {
  for (const std::string &text :
       {"order 1 after 2", "order one before 2", "order 1 before",
        "latency read 5", "order -1 before 2", "order 1 before 2 3"}) {
    EXPECT_THAT(RequestSchedule::Parse(text),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("order N before M")))
        << text;
  }
}

}  // namespace
}  // namespace dcfs
