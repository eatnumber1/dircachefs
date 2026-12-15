// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host-side test of the flight recorder's check
// (test/qemu/flight_recorder_check.h): a hand-built stream of a two-CPU guest
// passes, and each way the stream can fail to be an answer fails with its own
// named reason, so that a recorder that sent nothing, lost a page or could not
// read a counter never passes.
#include "test/qemu/flight_recorder_check.h"

#include <cstddef>
#include <cstdint>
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

// The counters the pages carry, which the tests tell pages and orders by.
constexpr uint64_t kTime10 = 10;
constexpr uint64_t kTime11 = 11;
constexpr uint64_t kTime12 = 12;
constexpr uint64_t kTime13 = 13;
constexpr uint64_t kTime20 = 20;
constexpr uint64_t kTime21 = 21;

// Where a frame is cut: inside its 12-byte header.
constexpr size_t kCutBytes = 7;

constexpr std::string_view kSetup = "uname=6.18.55-0-virt\ncpus=2\n";
constexpr std::string_view kStats =
    "cpu0 read_events=2 dropped=0 overrun=0 commit_overrun=0 entries=0\n"
    "cpu1 read_events=1 dropped=0 overrun=0 commit_overrun=0 entries=0\n";

std::string Record(FlightRecordKind kind, std::string_view text) {
  return EncodeFlightRecord(kind, text).value();
}

// Two events on CPU 0 and one on CPU 1, in one page each.
std::string Pages() {
  return EncodeFlightFrame(0, Page(kTime10, PrintEvent(0, "aaaaaaaa") +
                                                PrintEvent(1, "bbbbbbbb"))) +
         EncodeFlightFrame(1, Page(kTime11, PrintEvent(0, "cccccccc")));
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
  std::string torn =
      EncodeFlightFrame(0, Page(kTime12, PrintEvent(0, "dddddddd")));
  torn.resize(torn.size() / 2);
  EXPECT_THAT(CheckRecorderStream(whole + torn),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("the stream is cut")));
}

TEST(FlightRecorderCheckTest, RefusesAStreamWithNoEvents) {
  EXPECT_THAT(
      Check(
          kSetup, "",
          "cpu0 read_events=0 dropped=0 overrun=0 commit_overrun=0 entries=0\n"
          "cpu1 read_events=0 dropped=0 overrun=0 commit_overrun=0 "
          "entries=0\n"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("the stream has no events")));
}

TEST(FlightRecorderCheckTest, RefusesACountThatDiffersFromReadEvents) {
  EXPECT_THAT(
      Check(
          kSetup, Pages(),
          "cpu0 read_events=2 dropped=0 overrun=0 commit_overrun=0 entries=0\n"
          "cpu1 read_events=2 dropped=0 overrun=0 commit_overrun=0 "
          "entries=0\n"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               AllOf(HasSubstr("cpu1: decoded 1 events"),
                     HasSubstr("read_events=2"))));
}

TEST(FlightRecorderCheckTest, RefusesEventsThatTheStatsSayWereNotRead) {
  // CPU 1 decoded one event, its stats say none were read.
  EXPECT_THAT(
      Check(
          kSetup, Pages(),
          "cpu0 read_events=2 dropped=0 overrun=0 commit_overrun=0 entries=0\n"
          "cpu1 read_events=0 dropped=0 overrun=0 commit_overrun=0 "
          "entries=0\n"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("cpu1: decoded 1 events")));
}

TEST(FlightRecorderCheckTest, RefusesAnEventOnACpuNotInTheSetup) {
  std::string pages =
      Pages() + EncodeFlightFrame(2, Page(kTime12, PrintEvent(0, "eeeeeeee")));
  EXPECT_THAT(Check(kSetup, pages, kStats),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("cpu2: decoded 1 events")));
}

TEST(FlightRecorderCheckTest, RefusesNonzeroDropped) {
  EXPECT_THAT(
      Check(
          kSetup, Pages(),
          "cpu0 read_events=2 dropped=3 overrun=0 commit_overrun=0 entries=0\n"
          "cpu1 read_events=1 dropped=0 overrun=0 commit_overrun=0 "
          "entries=0\n"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("cpu0: dropped=3")));
}

TEST(FlightRecorderCheckTest, RefusesAMissingCounter) {
  EXPECT_THAT(
      Check(
          kSetup, Pages(),
          "cpu0 read_events=2 dropped=0 overrun=0 commit_overrun=0 entries=0\n"
          "cpu1 read_events=1 overrun=0 commit_overrun=0 entries=0\n"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               AllOf(HasSubstr("cpu1"), HasSubstr("counter \"dropped\""),
                     HasSubstr("missing"))));
}

TEST(FlightRecorderCheckTest, RefusesAnUnparsableCounter) {
  EXPECT_THAT(
      Check(kSetup, Pages(),
            "cpu0 read_events=two dropped=0 overrun=0 commit_overrun=0 "
            "entries=0\n"
            "cpu1 read_events=1 dropped=0 overrun=0 commit_overrun=0 "
            "entries=0\n"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               AllOf(HasSubstr("cpu0"), HasSubstr("counter \"read_events\""),
                     HasSubstr("not a number"))));
}

TEST(FlightRecorderCheckTest, RefusesACounterThatDoesNotFitIn64Bits) {
  EXPECT_THAT(
      Check(kSetup, Pages(),
            "cpu0 read_events=2 dropped=18446744073709551616 overrun=0 "
            "commit_overrun=0 entries=0\n"
            "cpu1 read_events=1 dropped=0 overrun=0 commit_overrun=0 "
            "entries=0\n"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               AllOf(HasSubstr("cpu0"), HasSubstr("counter \"dropped\""),
                     HasSubstr("not a number"))));
}

TEST(FlightRecorderCheckTest, RefusesARepeatedCounter) {
  EXPECT_THAT(
      Check(kSetup, Pages(),
            "cpu0 read_events=2 dropped=0 dropped=0 overrun=0 "
            "commit_overrun=0 entries=0\n"
            "cpu1 read_events=1 dropped=0 overrun=0 commit_overrun=0 "
            "entries=0\n"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               AllOf(HasSubstr("cpu0"), HasSubstr("counter \"dropped\""),
                     HasSubstr("twice"))));
}

TEST(FlightRecorderCheckTest, RefusesAStatsLineThatIsNotACpu) {
  EXPECT_THAT(
      Check(
          kSetup, Pages(),
          "cpu0 read_events=2 dropped=0 overrun=0 commit_overrun=0 entries=0\n"
          "cpu1 read_events=1 dropped=0 overrun=0 commit_overrun=0 entries=0\n"
          "total read_events=3\n"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("stats line \"total read_events=3\"")));
}

TEST(FlightRecorderCheckTest, RefusesStatsThatMissACpuOfTheSetup) {
  EXPECT_THAT(Check(kSetup, Pages(),
                    "cpu0 read_events=2 dropped=0 overrun=0 commit_overrun=0 "
                    "entries=0\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("stats record has no cpu1")));
}

TEST(FlightRecorderCheckTest, RefusesNonzeroOverrun) {
  EXPECT_THAT(Check(kSetup, Pages(),
                    "cpu0 read_events=2 dropped=0 overrun=4 commit_overrun=0 "
                    "entries=0\n"
                    "cpu1 read_events=1 dropped=0 overrun=0 commit_overrun=0 "
                    "entries=0\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("cpu0: overrun=4")));
}

TEST(FlightRecorderCheckTest, RefusesNonzeroCommitOverrun) {
  EXPECT_THAT(Check(kSetup, Pages(),
                    "cpu0 read_events=2 dropped=0 overrun=0 commit_overrun=0 "
                    "entries=0\n"
                    "cpu1 read_events=1 dropped=0 overrun=0 commit_overrun=5 "
                    "entries=0\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("cpu1: commit_overrun=5")));
}

// The last drain leaves nothing in the ring: entries is what is still in it.
TEST(FlightRecorderCheckTest, RefusesEntriesLeftInTheRingAfterTheLastDrain) {
  EXPECT_THAT(Check(kSetup, Pages(),
                    "cpu0 read_events=2 dropped=0 overrun=0 commit_overrun=0 "
                    "entries=7\n"
                    "cpu1 read_events=1 dropped=0 overrun=0 commit_overrun=0 "
                    "entries=0\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("cpu0: entries=7")));
}

TEST(FlightRecorderCheckTest, RefusesAStreamThatSaysItMissedEvents) {
  std::string pages =
      Pages() + EncodeFlightFrame(0, Page(kTime13, "", kMissedEvents));
  EXPECT_THAT(
      Check(kSetup, pages, kStats),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("missed events")));
}

TEST(FlightRecorderCheckTest, RefusesACpuNumberThatWrapsOntoARealOne) {
  // 2^32 as an int is CPU 0, which the stats record has already.
  EXPECT_THAT(
      Check(kSetup, Pages(),
            std::string(kStats) +
                "cpu4294967296 read_events=0 dropped=0 overrun=0 "
                "commit_overrun=0 entries=0\n"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("cpu4294967296")));
}

// Two CPUs with `count` markers each, one page per CPU.
std::string MarkerPages(int count) {
  std::string pages;
  for (int cpu = 0; cpu < 2; ++cpu) {
    std::string records;
    for (int i = 0; i < count; ++i) records += MarkerEvent(cpu, i);
    pages += EncodeFlightFrame(cpu, Page(kTime20 + cpu, records));
  }
  return pages;
}

TEST(FlightRecorderMarkersTest, AcceptsEveryMarkerOnItsCpuInOrder) {
  EXPECT_THAT(CheckMarkers(MarkerPages(3), 2, 3), IsOk());
}

TEST(FlightRecorderMarkersTest, RefusesAMissingMarker) {
  EXPECT_THAT(CheckMarkers(MarkerPages(2), 2, 3),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("cpu0 has 2 markers, want 3")));
}

TEST(FlightRecorderMarkersTest, RefusesAMarkerOnTheWrongCpu) {
  std::string wrong =
      EncodeFlightFrame(0,
                        Page(kTime20, MarkerEvent(1, 0) + MarkerEvent(0, 1))) +
      EncodeFlightFrame(1, Page(kTime21, MarkerEvent(1, 1)));
  EXPECT_THAT(CheckMarkers(wrong, 2, 2),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("flight-cpu1-000000 came on cpu0")));
}

TEST(FlightRecorderMarkersTest, RefusesMarkersOutOfOrder) {
  std::string swapped =
      EncodeFlightFrame(0,
                        Page(kTime20, MarkerEvent(0, 1) + MarkerEvent(0, 0))) +
      EncodeFlightFrame(1,
                        Page(kTime21, MarkerEvent(1, 0) + MarkerEvent(1, 1)));
  EXPECT_THAT(CheckMarkers(swapped, 2, 2),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("cpu0: marker 1 where 0 was due")));
}

TEST(FlightRecorderMarkersTest, RefusesAStreamThatDoesNotDecode) {
  std::string bytes = MarkerPages(1);
  bytes[0] ^= 0x01;
  EXPECT_THAT(CheckMarkers(bytes, 2, 1),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("the stream does not decode")));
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

// The check of a run that was killed
// (test/qemu/guest/flight_recorder_kill_test.cc): the recorder never got to
// stop, so there is no stats record, and the event of the task that hung is the
// answer.
TEST(FlightRecorderKilledTest, AcceptsACutStreamWithTheHungTasksEvent) {
  std::string bytes =
      Record(FlightRecordKind::kSetup, kSetup) +
      EncodeFlightFrame(0, Page(kTime10, PrintEvent(0, "hungtask")));
  EXPECT_THAT(CheckKilledStream(bytes, "hungtask"), IsOk());
  // The kill may land in the middle of a frame: the whole frames still answer.
  bytes += EncodeFlightFrame(1, Page(kTime11, PrintEvent(0, "cccccccc")))
               .substr(0, kCutBytes);
  EXPECT_THAT(CheckKilledStream(bytes, "hungtask"), IsOk());
}

TEST(FlightRecorderKilledTest, RefusesAStreamWithoutTheHungTasksEvent) {
  EXPECT_THAT(CheckKilledStream(Stream(kSetup, Pages(), ""), "hungtask"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("no event of hungtask")));
}

TEST(FlightRecorderKilledTest, RefusesAStreamWithNoSetupRecord) {
  EXPECT_THAT(
      CheckKilledStream(
          EncodeFlightFrame(0, Page(kTime10, PrintEvent(0, "hungtask"))),
          "hungtask"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("no setup record")));
}

TEST(FlightRecorderKilledTest, RefusesAStreamThatWasStoppedBeforeTheKill) {
  EXPECT_THAT(
      CheckKilledStream(
          Stream(kSetup,
                 EncodeFlightFrame(0, Page(kTime10, PrintEvent(0, "hungtask"))),
                 kStats),
          "hungtask"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("has a stats record")));
}

TEST(FlightRecorderKilledTest, RefusesAStreamThatDoesNotDecode) {
  std::string bytes = Stream(kSetup, Pages(), "");
  bytes[0] ^= 0x01;
  EXPECT_THAT(CheckKilledStream(bytes, "hungtask"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("the stream does not decode")));
}

}  // namespace
}  // namespace dcfs::testonly
