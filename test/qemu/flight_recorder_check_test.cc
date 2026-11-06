// SPDX-License-Identifier: MIT
// Host-side test of the flight recorder's check
// (test/qemu/flight_recorder_check.h): a hand-built stream of a two-CPU guest
// passes, and each way the stream can fail to be an answer fails with its own
// named reason, so that a recorder that sent nothing, lost a page or could not
// read a counter never passes.
#include "test/qemu/flight_recorder_check.h"

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/flight_decoder_test_helpers.h"
#include "test/qemu/flight_stream.h"

namespace dcfs::testonly {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::HasSubstr;

constexpr std::string_view kSetup = "uname=6.18.55-0-virt\ncpus=2\n";
constexpr std::string_view kStats =
    "cpu0 read_events=2 dropped=0 overrun=0 commit_overrun=0\n"
    "cpu1 read_events=1 dropped=0 overrun=0 commit_overrun=0\n";

std::string Record(FlightRecordKind kind, std::string_view text) {
  return EncodeFlightRecord(kind, text).value();
}

// Two events on CPU 0 and one on CPU 1, in one page each.
std::string Pages() {
  return EncodeFlightFrame(0, Page(10, PrintEvent(0, "aaaaaaaa") +
                                           PrintEvent(1, "bbbbbbbb"))) +
         EncodeFlightFrame(1, Page(11, PrintEvent(0, "cccccccc")));
}

std::string Stream(std::string_view setup, std::string_view pages,
                   std::string_view stats) {
  std::string out;
  if (!setup.empty()) out += Record(FlightRecordKind::kSetup, setup);
  out += pages;
  if (!stats.empty()) out += Record(FlightRecordKind::kStats, stats);
  return out;
}

absl::Status Check(std::string_view setup, std::string_view pages,
                   std::string_view stats) {
  return CheckRecorderStream(Stream(setup, pages, stats));
}

TEST(FlightRecorderCheckTest, AcceptsAWholeLosslessStream) {
  EXPECT_THAT(Check(kSetup, Pages(), kStats), IsOk());
}

TEST(FlightRecorderCheckTest, RefusesAStreamWithNoSetupRecord) {
  EXPECT_THAT(Check("", Pages(), kStats),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("no setup record")));
}

TEST(FlightRecorderCheckTest, RefusesASetupRecordWithoutAUname) {
  EXPECT_THAT(Check("cpus=2\n", Pages(), kStats),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("setup record has no uname")));
}

TEST(FlightRecorderCheckTest, RefusesASetupRecordWithoutCpus) {
  EXPECT_THAT(Check("uname=6.18.55-0-virt\n", Pages(), kStats),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("setup record has no cpus")));
}

TEST(FlightRecorderCheckTest, RefusesACpusCountThatIsNotANumber) {
  EXPECT_THAT(Check("uname=6.18.55-0-virt\ncpus=two\n", Pages(), kStats),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("setup record has no cpus")));
}

TEST(FlightRecorderCheckTest, RefusesAStreamWithNoStatsRecord) {
  EXPECT_THAT(Check(kSetup, Pages(), ""),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("no stats record")));
}

TEST(FlightRecorderCheckTest, RefusesACutStream) {
  std::string whole = Stream(kSetup, Pages(), kStats);
  std::string torn = EncodeFlightFrame(0, Page(12, PrintEvent(0, "dddddddd")));
  torn.resize(torn.size() / 2);
  EXPECT_THAT(CheckRecorderStream(whole + torn),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("the stream is cut")));
}

TEST(FlightRecorderCheckTest, RefusesAStreamWithNoEvents) {
  EXPECT_THAT(
      Check(kSetup, "",
            "cpu0 read_events=0 dropped=0 overrun=0 commit_overrun=0\n"
            "cpu1 read_events=0 dropped=0 overrun=0 commit_overrun=0\n"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("the stream has no events")));
}

TEST(FlightRecorderCheckTest, RefusesACountThatDiffersFromReadEvents) {
  EXPECT_THAT(
      Check(kSetup, Pages(),
            "cpu0 read_events=2 dropped=0 overrun=0 commit_overrun=0\n"
            "cpu1 read_events=2 dropped=0 overrun=0 commit_overrun=0\n"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               AllOf(HasSubstr("cpu1: decoded 1 events"),
                     HasSubstr("read_events=2"))));
}

TEST(FlightRecorderCheckTest, RefusesEventsThatTheStatsSayWereNotRead) {
  // CPU 1 decoded one event, its stats say none were read.
  EXPECT_THAT(
      Check(kSetup, Pages(),
            "cpu0 read_events=2 dropped=0 overrun=0 commit_overrun=0\n"
            "cpu1 read_events=0 dropped=0 overrun=0 commit_overrun=0\n"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("cpu1: decoded 1 events")));
}

TEST(FlightRecorderCheckTest, RefusesAnEventOnACpuNotInTheSetup) {
  std::string pages =
      Pages() + EncodeFlightFrame(2, Page(12, PrintEvent(0, "eeeeeeee")));
  EXPECT_THAT(Check(kSetup, pages, kStats),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("cpu2: decoded 1 events")));
}

TEST(FlightRecorderCheckTest, RefusesNonzeroDropped) {
  EXPECT_THAT(
      Check(kSetup, Pages(),
            "cpu0 read_events=2 dropped=3 overrun=0 commit_overrun=0\n"
            "cpu1 read_events=1 dropped=0 overrun=0 commit_overrun=0\n"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("cpu0: dropped=3")));
}

TEST(FlightRecorderCheckTest, RefusesAMissingCounter) {
  EXPECT_THAT(
      Check(kSetup, Pages(),
            "cpu0 read_events=2 dropped=0 overrun=0 commit_overrun=0\n"
            "cpu1 read_events=1 overrun=0 commit_overrun=0\n"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               AllOf(HasSubstr("cpu1"), HasSubstr("counter \"dropped\""),
                     HasSubstr("missing"))));
}

TEST(FlightRecorderCheckTest, RefusesAnUnparsableCounter) {
  EXPECT_THAT(
      Check(kSetup, Pages(),
            "cpu0 read_events=two dropped=0 overrun=0 commit_overrun=0\n"
            "cpu1 read_events=1 dropped=0 overrun=0 commit_overrun=0\n"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               AllOf(HasSubstr("cpu0"), HasSubstr("counter \"read_events\""),
                     HasSubstr("not a number"))));
}

TEST(FlightRecorderCheckTest, RefusesACounterThatDoesNotFitIn64Bits) {
  EXPECT_THAT(
      Check(kSetup, Pages(),
            "cpu0 read_events=2 dropped=18446744073709551616 overrun=0 "
            "commit_overrun=0\n"
            "cpu1 read_events=1 dropped=0 overrun=0 commit_overrun=0\n"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               AllOf(HasSubstr("cpu0"), HasSubstr("counter \"dropped\""),
                     HasSubstr("not a number"))));
}

TEST(FlightRecorderCheckTest, RefusesARepeatedCounter) {
  EXPECT_THAT(
      Check(kSetup, Pages(),
            "cpu0 read_events=2 dropped=0 dropped=0 overrun=0 "
            "commit_overrun=0\n"
            "cpu1 read_events=1 dropped=0 overrun=0 commit_overrun=0\n"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               AllOf(HasSubstr("cpu0"), HasSubstr("counter \"dropped\""),
                     HasSubstr("twice"))));
}

TEST(FlightRecorderCheckTest, RefusesAStatsLineThatIsNotACpu) {
  EXPECT_THAT(Check(kSetup, Pages(),
                    "cpu0 read_events=2 dropped=0 overrun=0 commit_overrun=0\n"
                    "cpu1 read_events=1 dropped=0 overrun=0 commit_overrun=0\n"
                    "total read_events=3\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("stats line \"total read_events=3\"")));
}

TEST(FlightRecorderCheckTest, RefusesStatsThatMissACpuOfTheSetup) {
  EXPECT_THAT(
      Check(kSetup, Pages(),
            "cpu0 read_events=2 dropped=0 overrun=0 commit_overrun=0\n"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("stats record has no cpu1")));
}

TEST(FlightRecorderCheckTest, RefusesAStreamThatDoesNotDecode) {
  std::string bytes = Stream(kSetup, Pages(), kStats);
  bytes[0] ^= 0x01;  // the first frame's magic
  EXPECT_THAT(CheckRecorderStream(bytes),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("the stream does not decode")));
}

TEST(FlightRecorderCheckTest, SaysEveryReasonThatFailed) {
  EXPECT_THAT(Check("", Pages(), ""),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       AllOf(HasSubstr("no setup record"),
                             HasSubstr("no stats record"), HasSubstr("; "))));
}

TEST(FlightRecorderCheckTest, TheFailedRecorderCheckWantsAnEmptyStream) {
  EXPECT_THAT(CheckNoRecorderStream(""), IsOk());
  EXPECT_THAT(CheckNoRecorderStream(Record(FlightRecordKind::kSetup, kSetup)),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("the failed recorder sent")));
}

}  // namespace
}  // namespace dcfs::testonly
