// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/request_schedule.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/request_selector.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Optional;
using ::testing::UnorderedElementsAre;

constexpr std::size_t kTwoDisks = 2;
constexpr std::uint64_t kThird = 2;
constexpr std::uint64_t kFourth = 3;
constexpr std::uint64_t kNever = 9;
constexpr int kThreeRequests = 3;

TEST(RequestScheduleTest, NoRulesBlockNothing) {
  ASSERT_OK_AND_ASSIGN(RequestSchedule schedule, RequestSchedule::Parse(""));
  EXPECT_EQ(schedule.Submit(0, RequestKind::kOther), 0);
  EXPECT_EQ(schedule.Submit(0, RequestKind::kOther), 1);
  EXPECT_FALSE(schedule.Blocked(0));
  EXPECT_FALSE(schedule.Blocked(1));
  EXPECT_THAT(schedule.Unfinished(), IsEmpty());
}

TEST(RequestScheduleTest, OnlyCompletionsARuleNamesFirstAreRemembered) {
  ASSERT_OK_AND_ASSIGN(RequestSchedule none, RequestSchedule::Parse(""));
  for (std::uint64_t i = 0; i < kThreeRequests; ++i) {
    none.Submit(0, RequestKind::kOther);
    EXPECT_THAT(none.Complete(i), IsOk());
  }
  EXPECT_EQ(none.TrackedCompletions(), 0u);

  ASSERT_OK_AND_ASSIGN(RequestSchedule some,
                       RequestSchedule::Parse("order 1 before 2"));
  for (std::uint64_t i = 0; i < kThreeRequests; ++i) {
    some.Submit(0, RequestKind::kOther);
    EXPECT_THAT(some.Complete(i), IsOk());
  }
  EXPECT_EQ(some.TrackedCompletions(), 1u);
  EXPECT_FALSE(some.Blocked(2));
}

TEST(RequestScheduleTest, ARuleBlocksTheLaterRequestUntilTheEarlierCompletes) {
  ASSERT_OK_AND_ASSIGN(RequestSchedule schedule,
                       RequestSchedule::Parse("order 1 before 0"));
  schedule.Submit(0, RequestKind::kOther);
  schedule.Submit(0, RequestKind::kOther);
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
  for (int i = 0; i < kThreeRequests; ++i) {
    schedule.Submit(0, RequestKind::kOther);
  }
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
  schedule.Submit(0, RequestKind::kOther);
  schedule.Defer(0, [] { return absl::OkStatus(); });
  EXPECT_THAT(schedule.Unfinished(),
              ElementsAre(HasSubstr("request 0 waits for request 9, which was "
                                    "never submitted")));
}

TEST(RequestScheduleTest, ARuleWhoseFirstRequestNeverCompletesIsUnfinished) {
  ASSERT_OK_AND_ASSIGN(RequestSchedule schedule,
                       RequestSchedule::Parse("order 1 before 0"));
  schedule.Submit(0, RequestKind::kOther);
  schedule.Submit(0, RequestKind::kOther);
  schedule.Defer(0, [] { return absl::OkStatus(); });
  EXPECT_THAT(schedule.Unfinished(),
              ElementsAre(HasSubstr("request 0 waits for request 1, which has "
                                    "not completed")));
}

TEST(RequestScheduleTest, ARuleNamingARequestNeverSubmittedAtAllHolds) {
  ASSERT_OK_AND_ASSIGN(RequestSchedule schedule,
                       RequestSchedule::Parse("order 0 before 9"));
  schedule.Submit(0, RequestKind::kOther);
  EXPECT_THAT(schedule.Complete(0), IsOk());
  EXPECT_THAT(schedule.Unfinished(), IsEmpty());
  EXPECT_FALSE(schedule.Blocked(0));
  EXPECT_FALSE(schedule.Blocked(kNever));
}

TEST(RequestScheduleTest, AnErrorOfAReleaseIsReturned) {
  ASSERT_OK_AND_ASSIGN(RequestSchedule schedule,
                       RequestSchedule::Parse("order 1 before 0"));
  schedule.Submit(0, RequestKind::kOther);
  schedule.Submit(0, RequestKind::kOther);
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

// A rule by kind counts the requests of that kind on that disk, in submit
// order: the flush is the guest's 3rd request but flush 0 of disk 1.
TEST(RequestScheduleTest, ARuleByKindCountsRequestsOfThatKindOnThatDisk) {
  ASSERT_OK_AND_ASSIGN(
      RequestSchedule schedule,
      RequestSchedule::Parse("order disk 1 flush 0 before disk 0 write 1"));
  EXPECT_EQ(schedule.Submit(0, RequestKind::kWrite), 0);
  EXPECT_EQ(schedule.Submit(0, RequestKind::kRead), 1);
  EXPECT_EQ(schedule.Submit(1, RequestKind::kFlush), kThird);
  EXPECT_EQ(schedule.Submit(0, RequestKind::kWrite), kFourth);
  EXPECT_FALSE(schedule.Blocked(0));
  EXPECT_FALSE(schedule.Blocked(1));
  EXPECT_FALSE(schedule.Blocked(kThird));
  EXPECT_TRUE(schedule.Blocked(kFourth));
  std::vector<std::uint64_t> released;
  schedule.Defer(kFourth, [log = &released] {
    log->push_back(kFourth);
    return absl::OkStatus();
  });
  EXPECT_THAT(schedule.Complete(kThird), IsOk());
  EXPECT_THAT(released, ElementsAre(kFourth));
  EXPECT_FALSE(schedule.Blocked(kFourth));
}

TEST(RequestScheduleTest, TheGlobalAndKindFormsMixOnEitherSide) {
  ASSERT_OK_AND_ASSIGN(
      RequestSchedule schedule,
      RequestSchedule::Parse(
          "order 0 before disk 0 flush 0; order disk 0 flush 0 before 3"));
  EXPECT_EQ(schedule.Submit(0, RequestKind::kWrite), 0);
  EXPECT_EQ(schedule.Submit(0, RequestKind::kFlush), 1);
  EXPECT_EQ(schedule.Submit(0, RequestKind::kOther), kThird);
  EXPECT_EQ(schedule.Submit(0, RequestKind::kOther), kFourth);
  EXPECT_TRUE(schedule.Blocked(1));
  EXPECT_TRUE(schedule.Blocked(kFourth));
  EXPECT_THAT(schedule.Complete(0), IsOk());
  EXPECT_FALSE(schedule.Blocked(1));
  EXPECT_TRUE(schedule.Blocked(kFourth));
  EXPECT_THAT(schedule.Complete(1), IsOk());
  EXPECT_FALSE(schedule.Blocked(kFourth));
}

// The numbers of kinds are separate: another disk's or another kind's
// request does not advance the count a rule names.
TEST(RequestScheduleTest, OtherKindsAndDisksDoNotAdvanceTheCount) {
  ASSERT_OK_AND_ASSIGN(
      RequestSchedule schedule,
      RequestSchedule::Parse("order disk 0 flush 0 before disk 0 write 0",
                             kTwoDisks));
  schedule.Submit(1, RequestKind::kWrite);
  schedule.Submit(0, RequestKind::kRead);
  std::uint64_t write = schedule.Submit(0, RequestKind::kWrite);
  EXPECT_TRUE(schedule.Blocked(write));
}

TEST(RequestScheduleTest, UnfinishedNamesTheRulesAsWritten) {
  ASSERT_OK_AND_ASSIGN(
      RequestSchedule schedule,
      RequestSchedule::Parse("order disk 0 flush 0 before disk 0 write 0;"
                             "order disk 1 read 4 before disk 0 write 0"));
  std::uint64_t write = schedule.Submit(0, RequestKind::kWrite);
  schedule.Defer(write, [] { return absl::OkStatus(); });
  schedule.Submit(0, RequestKind::kFlush);
  EXPECT_THAT(schedule.Unfinished(),
              UnorderedElementsAre(
                  "disk 0 write 0 waits for disk 0 flush 0, which has not "
                  "completed",
                  "disk 0 write 0 waits for disk 1 read 4, which was never "
                  "submitted"));
}

TEST(RequestScheduleTest, AKindRuleWhoseRequestIsNeverMadeHolds) {
  ASSERT_OK_AND_ASSIGN(
      RequestSchedule schedule,
      RequestSchedule::Parse("order disk 0 write 0 before disk 0 flush 0"));
  std::uint64_t read = schedule.Submit(0, RequestKind::kRead);
  EXPECT_FALSE(schedule.Blocked(read));
  EXPECT_THAT(schedule.Complete(read), IsOk());
  EXPECT_EQ(schedule.TrackedCompletions(), 0u);
  EXPECT_THAT(schedule.Unfinished(), IsEmpty());
}

// One request has two names, so a rule can make it wait for itself where
// Parse sees two different requests: `order 0 before disk 0 read 0` when
// request 0 is disk 0's read 0.
TEST(RequestScheduleTest, ARequestNamedAfterItselfByAnotherNameIsRefused) {
  ASSERT_OK_AND_ASSIGN(RequestSchedule schedule,
                       RequestSchedule::Parse("order 0 before disk 0 read 0"));
  std::uint64_t read = schedule.Submit(0, RequestKind::kRead);
  EXPECT_TRUE(schedule.Blocked(read));
  EXPECT_THAT(schedule.CheckNoSelfWait(read),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("request 0 = disk 0 read 0 waits for itself "
                                 "through request 0")));
}

// `order 0 before 1` with `order disk 0 read 1 before disk 0 read 0`, the
// two reads being requests 0 and 1: 0 waits for read 1 (request 1), which
// waits for request 0. The first deferral is no cycle yet, as request 1 has
// not been submitted; the second closes it.
TEST(RequestScheduleTest, ACycleThroughTwoNamesIsRefusedWhenItCloses) {
  ASSERT_OK_AND_ASSIGN(
      RequestSchedule schedule,
      RequestSchedule::Parse(
          "order 0 before 1; order disk 0 read 1 before disk 0 read 0"));
  std::uint64_t first = schedule.Submit(0, RequestKind::kRead);
  ASSERT_TRUE(schedule.Blocked(first));
  EXPECT_THAT(schedule.CheckNoSelfWait(first), IsOk());
  schedule.Defer(first, [] { return absl::OkStatus(); });
  std::uint64_t second = schedule.Submit(0, RequestKind::kRead);
  ASSERT_TRUE(schedule.Blocked(second));
  EXPECT_THAT(schedule.CheckNoSelfWait(second),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("request 1 = disk 0 read 1 waits for itself "
                                 "through request 0, disk 0 read 1")));
}

TEST(RequestScheduleTest, AWaitForARequestNotYetSubmittedIsNoCycle) {
  ASSERT_OK_AND_ASSIGN(RequestSchedule schedule,
                       RequestSchedule::Parse("order 9 before disk 0 read 0"));
  std::uint64_t read = schedule.Submit(0, RequestKind::kRead);
  ASSERT_TRUE(schedule.Blocked(read));
  EXPECT_THAT(schedule.CheckNoSelfWait(read), IsOk());
}

TEST(RequestScheduleTest, RulesOfAKindThatCanNeverHoldAreRefused) {
  EXPECT_THAT(
      RequestSchedule::Parse("order disk 0 write 2 before disk 0 write 2"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("disk 0 write 2 cannot complete before itself")));
  EXPECT_THAT(RequestSchedule::Parse("order disk 0 write 1 before 4;"
                                     "order 4 before disk 0 write 1"),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("cycle")));
}

TEST(RequestScheduleTest, AnUnknownKindIsRefused) {
  EXPECT_THAT(RequestSchedule::Parse("order disk 0 trim 0 before 1"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("unknown request kind 'trim'")));
}

TEST(RequestScheduleTest, FuaIsRefusedWithTheReasonItIsNotAKind) {
  EXPECT_THAT(RequestSchedule::Parse("order 1 before disk 0 fua 0"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("virtio-blk has no FUA")));
}

TEST(RequestScheduleTest, ADiskPastTheDeviceCountIsRefusedWhenItIsKnown) {
  EXPECT_THAT(
      RequestSchedule::Parse("order disk 2 write 0 before 1", kTwoDisks),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("disk 2 does not exist: the run has 2 disks")));
  EXPECT_THAT(
      RequestSchedule::Parse("order 1 before disk 1 flush 0", kTwoDisks),
      IsOk());
  // Not known: the host finds out at kick, by the request never coming.
  EXPECT_THAT(RequestSchedule::Parse("order disk 9 write 0 before 1"), IsOk());
}

TEST(RequestScheduleTest, SelectorsOfAnotherShapeAreRefused) {
  for (const std::string &text :
       {"order disk 0 write before 1", "order disk x write 0 before 1",
        "order disk 0 write 0 before", "order disk 0 write 0 before disk 0",
        "order disk 0 write 0 before 1 disk 0 write 1",
        "order disk 0 write -1 before 1"}) {
    EXPECT_THAT(RequestSchedule::Parse(text),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("order N before M")))
        << text;
  }
}

TEST(RequestScheduleCutTest, ACutRuleKeepsItsWritesAndTheirSectors) {
  constexpr std::string_view kRule =
      "cut at disk 0 write 1 keep {disk 0 write 0 sectors 0-1 3, "
      "disk 1 write 2}";
  ASSERT_OK_AND_ASSIGN(RequestSchedule schedule,
                       RequestSchedule::Parse(kRule, kTwoDisks));
  auto sectors = [](std::uint64_t first, std::uint64_t last) {
    return AllOf(Field(&SectorRange::first, first),
                 Field(&SectorRange::last, last));
  };
  EXPECT_THAT(
      schedule.cut(),
      Optional(AllOf(
          Field(&PowerCut::at,
                RequestSelector::OfKind(0, RequestKind::kWrite, 1)),
          Field(&PowerCut::text, kRule),
          Field(
              &PowerCut::keep,
              ElementsAre(
                  AllOf(
                      Field(&KeptWrite::write,
                            RequestSelector::OfKind(0, RequestKind::kWrite, 0)),
                      Field(&KeptWrite::sectors,
                            Optional(ElementsAre(sectors(0, 1),
                                                 sectors(kFourth, kFourth))))),
                  AllOf(Field(&KeptWrite::write,
                              RequestSelector::OfKind(1, RequestKind::kWrite,
                                                      kThird)),
                        Field(&KeptWrite::sectors, Eq(std::nullopt))))))));

  ASSERT_OK_AND_ASSIGN(RequestSchedule none,
                       RequestSchedule::Parse("cut at 4 keep {}"));
  EXPECT_THAT(none.cut(), Optional(Field(&PowerCut::keep, IsEmpty())));
}

// The cut's request is found at its submission, and so are the kept writes.
TEST(RequestScheduleCutTest, TheCutIsReachedWhenItsRequestIsSubmitted) {
  ASSERT_OK_AND_ASSIGN(
      RequestSchedule schedule,
      RequestSchedule::Parse("cut at disk 0 write 1 keep {disk 0 write 0}"));
  EXPECT_FALSE(schedule.CutsAt(schedule.Submit(0, RequestKind::kWrite)));
  EXPECT_FALSE(schedule.CutsAt(schedule.Submit(0, RequestKind::kFlush)));
  EXPECT_FALSE(schedule.cut_reached());
  EXPECT_THAT(schedule.Unfinished(),
              ElementsAre(HasSubstr("cut at disk 0 write 1 was never "
                                    "reached")));
  EXPECT_TRUE(schedule.CutsAt(schedule.Submit(0, RequestKind::kWrite)));
  EXPECT_TRUE(schedule.cut_reached());
  EXPECT_THAT(schedule.Unfinished(), IsEmpty());
  EXPECT_EQ(
      schedule.Resolve(RequestSelector::OfKind(0, RequestKind::kWrite, 0)), 0u);
}

TEST(RequestScheduleCutTest, KeepSetsThatCannotBeAreRefused) {
  for (const auto &[text, why] :
       std::vector<std::pair<std::string, std::string>>{
           {"cut at 1 keep {0}", "names a write as `disk D write K`"},
           {"cut at 1 keep {disk 0 read 0}",
            "names a write as `disk D write K`"},
           {"cut at 1 keep {disk 0 write 0, disk 0 write 0}", "named twice"},
           {"cut at disk 0 write 0 keep {disk 0 write 0}",
            "never reaches the disk"},
           {"cut at 1 keep {}; cut at 2 keep {}", "one power cut"},
           {"cut at 1 keep {disk 0 write 0 sectors 3-1}", "3-1"}}) {
    EXPECT_THAT(RequestSchedule::Parse(text),
                StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr(why)))
        << text;
  }
}

TEST(RequestScheduleCutTest, CutRulesOfAnotherShapeAreRefused) {
  for (const std::string &text :
       {"cut at 1", "cut 1 keep {}", "cut at 1 keep {disk 0 write 0",
        "cut at 1 keep disk 0 write 0}", "cut at 1 keep {} 2",
        "cut at 1 keep {disk 0 write 0 sectors}",
        "cut at 1 keep {disk 0 write 0 sectors x}",
        "cut at 1 keep {disk 0 write 0 sectors 1-}", "cut at 1 keep {,}",
        "cut at 1 keep {disk 0 write 0,}"}) {
    EXPECT_THAT(RequestSchedule::Parse(text),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("cut at N keep {")))
        << text;
  }
}

TEST(RequestSelectorTest, ToStringIsTheFormWritten) {
  EXPECT_EQ(RequestSelector::Global(7).ToString(), "request 7");
  EXPECT_EQ(RequestSelector::OfKind(1, RequestKind::kFlush, 2).ToString(),
            "disk 1 flush 2");
}

}  // namespace
}  // namespace dcfs
