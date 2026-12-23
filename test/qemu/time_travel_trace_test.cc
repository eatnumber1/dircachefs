// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of the time-travel trace (row F1540): the order of its lines,
// the drop of the oldest once it is full, and their exact text.
#include "test/qemu/time_travel_trace.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/time_travel_message.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

// Virtual times, in ns.
constexpr std::uint64_t kRequested = 100;
// The last op of enum um_timetravel_ops (BROADCAST) and a number past it.
constexpr std::uint32_t kLastOp = 9;
constexpr std::uint32_t kNotAnOp = 77;

TEST(TimeTravelTraceTest, AnEmptyTraceHasNoLines) {
  EXPECT_THAT(TimeTravelTrace().Lines(), IsEmpty());
}

TEST(TimeTravelTraceTest, LinesAreOldestFirstWithDirectionOpTimeSeqAndNow) {
  TimeTravelTrace trace;
  trace.Record(TimeTravelDirection::kGuestToHost,
               {.op = TimeTravelOp::kRequest, .seq = 2, .time = kRequested}, 0);
  trace.Record(TimeTravelDirection::kHostToGuest,
               {.op = TimeTravelOp::kRun, .seq = 1, .time = kRequested},
               kRequested);
  EXPECT_THAT(trace.Lines(),
              ElementsAre("guest->host REQUEST time=100 seq=2 now=0",
                          "host->guest RUN time=100 seq=1 now=100"));
}

TEST(TimeTravelTraceTest, EveryOpHasItsHeadersName) {
  std::vector<std::string> names;
  for (std::uint32_t op = 0; op <= kLastOp; ++op) {
    names.push_back(TimeTravelOpName(static_cast<TimeTravelOp>(op)));
  }
  EXPECT_THAT(names,
              ElementsAre("ACK", "START", "REQUEST", "WAIT", "GET", "UPDATE",
                          "RUN", "FREE_UNTIL", "GET_TOD", "BROADCAST"));
  EXPECT_EQ(TimeTravelOpName(static_cast<TimeTravelOp>(kNotAnOp)), "OP(77)");
}

TEST(TimeTravelTraceTest, ExactlyFullKeepsEveryMessage) {
  TimeTravelTrace trace;
  for (std::size_t i = 0; i < kTimeTravelTraceMessages; ++i) {
    trace.Record(
        TimeTravelDirection::kGuestToHost,
        {.op = TimeTravelOp::kGet, .seq = static_cast<uint32_t>(i), .time = 0},
        0);
  }
  std::vector<std::string> lines = trace.Lines();
  ASSERT_EQ(lines.size(), kTimeTravelTraceMessages);
  EXPECT_EQ(lines.front(), "guest->host GET time=0 seq=0 now=0");
  EXPECT_EQ(lines.back(), absl::StrCat("guest->host GET time=0 seq=",
                                       kTimeTravelTraceMessages - 1, " now=0"));
}

// Three past full: the first three are gone, and the rest are still in the
// order they came.
TEST(TimeTravelTraceTest, WrapsAroundDroppingTheOldest) {
  constexpr std::size_t kExtra = 3;
  TimeTravelTrace trace;
  for (std::size_t i = 0; i < kTimeTravelTraceMessages + kExtra; ++i) {
    trace.Record(
        TimeTravelDirection::kHostToGuest,
        {.op = TimeTravelOp::kAck, .seq = static_cast<uint32_t>(i), .time = 0},
        i);
  }
  std::vector<std::string> lines = trace.Lines();
  ASSERT_EQ(lines.size(), kTimeTravelTraceMessages);
  for (std::size_t i = 0; i < lines.size(); ++i) {
    std::size_t seq = i + kExtra;
    EXPECT_EQ(lines[i],
              absl::StrCat("host->guest ACK time=0 seq=", seq, " now=", seq));
  }
}

}  // namespace
}  // namespace dcfs
