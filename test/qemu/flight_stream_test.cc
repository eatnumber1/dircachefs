// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/flight_stream.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/flight_decoder_test_helpers.h"

namespace dcfs::testonly {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

// Byte offsets in a frame, from the FLT1 layout in flight_stream.h, and in a
// page, from the header in flight_decoder.h.
constexpr size_t kMagicOffset = 0;
constexpr size_t kLengthOffset = 6;
constexpr size_t kKindOffset = 8;
constexpr size_t kPageDataOffset = 16;
// The counters the pages carry, which the tests order events by, and the cpu
// a frame names.
constexpr uint64_t kTime9 = 9;
constexpr uint64_t kTime10 = 10;
constexpr uint64_t kTime11 = 11;
constexpr uint64_t kTime20 = 20;
constexpr uint16_t kCpu7 = 7;
constexpr uint16_t kCpuId = 0xabcd;
// A frame kind no one defines.
constexpr char kUnknownKind = 3;
// The page header only: no record bytes after it.
constexpr size_t kHeaderOnlyPageBytes = kPageDataOffset;
// A text record of the size the format refuses (4096 bytes is the longest),
// and the high byte of its length, 0x1000.
constexpr size_t kOversizedBytes = 4096;
constexpr char kOversizedLengthHighByte = 0x10;
// A byte the test stores where the page's missed-events count begins.
constexpr char kStoredCount = 42;
// A record's header (flight_decoder.h) is 4 bytes; the payload follows it.
constexpr size_t kRecordHeaderBytes = 4;

auto Event(uint16_t cpu, uint64_t timestamp, const std::string &record) {
  return AllOf(
      Field(&FlightFrameEvent::cpu, cpu),
      Field(&FlightFrameEvent::timestamp, timestamp),
      Field(&FlightFrameEvent::payload, record.substr(kRecordHeaderBytes)));
}

// A text record that is valid by construction.
std::string Record(FlightRecordKind kind, std::string_view text) {
  return EncodeFlightRecord(kind, text).value();
}

TEST(FlightStreamTest, MergesTwoCpusByCounterThenCpuThenArrival) {
  std::string a = PrintEvent(0, "aaaaaaaa");
  std::string b = PrintEvent(0, "bbbbbbbb");
  std::string c = PrintEvent(0, "cccccccc");
  std::string d = PrintEvent(2, "dddddddd");
  auto stream = DecodeFlightStream(
      EncodeFlightFrame(2, Page(kTime10, a + b + d)) +
      EncodeFlightFrame(1, Page(kTime9, c + PrintEvent(1, "cccccccc"))) +
      EncodeFlightFrame(2, Page(kTime10, c)));
  ASSERT_THAT(stream, IsOk());
  EXPECT_FALSE(stream->cut);
  EXPECT_EQ(stream->missed_events, 0u);
  EXPECT_THAT(stream->events,
              ElementsAre(Event(1, 9, c), Event(1, 10, c), Event(2, 10, a),
                          Event(2, 10, b), Event(2, 10, c), Event(2, 12, d)));
}

TEST(FlightStreamTest, EmptyStreamIsNotCut) {
  auto stream = DecodeFlightStream("");
  ASSERT_THAT(stream, IsOk());
  EXPECT_THAT(stream->events, IsEmpty());
  EXPECT_FALSE(stream->cut);
  EXPECT_EQ(stream->missed_events, 0u);
}

TEST(FlightStreamTest, EveryPartialFrameKeepsEarlierWholeFrames) {
  std::string record = PrintEvent(0, "abcdefgh");
  std::string frame = EncodeFlightFrame(kCpu7, Page(kTime20, record));
  for (size_t length = 1; length < frame.size(); ++length) {
    SCOPED_TRACE(length);
    auto stream = DecodeFlightStream(frame + frame.substr(0, length));
    ASSERT_THAT(stream, IsOk());
    EXPECT_TRUE(stream->cut);
    EXPECT_THAT(stream->events, ElementsAre(Event(kCpu7, kTime20, record)));
  }
}

TEST(FlightStreamTest, EncodesTheSpecifiedLittleEndianHeaderAndExactPage) {
  std::string page = Page(1, "");
  page.resize(kHeaderOnlyPageBytes);
  EXPECT_EQ(EncodeFlightFrame(kCpuId, page),
            std::string("FLT1\xcd\xab\x10\0\0\0\0\0", 12) + page);
  auto stream = DecodeFlightStream(EncodeFlightFrame(kCpuId, page));
  ASSERT_THAT(stream, IsOk());
  EXPECT_THAT(stream->events, IsEmpty());
  EXPECT_FALSE(stream->cut);
}

TEST(FlightStreamTest, RefusesBadMagic) {
  std::string frame = EncodeFlightFrame(0, Page(0, ""));
  frame[kMagicOffset] = 'x';
  EXPECT_THAT(DecodeFlightStream(frame),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("magic")));
}

TEST(FlightStreamTest, RefusesUnknownKind) {
  std::string frame = EncodeFlightFrame(0, Page(0, ""));
  frame[kKindOffset] = kUnknownKind;
  EXPECT_THAT(DecodeFlightStream(frame),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       AllOf(HasSubstr("frame 1"), HasSubstr("kind"))));
}

TEST(FlightStreamTest, SetupAndStatsRecordsRoundTripWithPagesAroundThem) {
  std::string a = PrintEvent(0, "aaaaaaaa");
  std::string b = PrintEvent(0, "bbbbbbbb");
  std::string setup_text = "uname=6.18.59-0-virt\ncpus=2\n";
  std::string stats_text =
      "cpu0 read_events=1 dropped=0 overrun=0 commit_overrun=0\n"
      "cpu1 read_events=1 dropped=0 overrun=0 commit_overrun=0\n";
  auto stream =
      DecodeFlightStream(Record(FlightRecordKind::kSetup, setup_text) +
                         EncodeFlightFrame(0, Page(kTime10, a)) +
                         EncodeFlightFrame(1, Page(kTime11, b)) +
                         Record(FlightRecordKind::kStats, stats_text));
  ASSERT_THAT(stream, IsOk());
  EXPECT_FALSE(stream->cut);
  EXPECT_EQ(stream->missed_events, 0u);
  EXPECT_EQ(stream->setup, setup_text);
  EXPECT_EQ(stream->stats, stats_text);
  EXPECT_THAT(stream->events, ElementsAre(Event(0, 10, a), Event(1, 11, b)));
}

TEST(FlightStreamTest, RepeatedSetupAndStatsKeepLast) {
  auto stream =
      DecodeFlightStream(Record(FlightRecordKind::kSetup, "setup1\n") +
                         Record(FlightRecordKind::kSetup, "setup2\n") +
                         Record(FlightRecordKind::kStats, "stats1\n") +
                         Record(FlightRecordKind::kStats, "stats2\n"));
  ASSERT_THAT(stream, IsOk());
  EXPECT_FALSE(stream->cut);
  EXPECT_THAT(stream->events, IsEmpty());
  EXPECT_EQ(stream->setup, "setup2\n");
  EXPECT_EQ(stream->stats, "stats2\n");
}

TEST(FlightStreamTest, TheEncoderRefusesATextRecordOfZeroOrTooManyBytes) {
  // 65537 is the size whose 16-bit length would wrap to 1.
  for (size_t size : {size_t{0}, size_t{4097}, size_t{65536}, size_t{65537}}) {
    EXPECT_THAT(
        EncodeFlightRecord(FlightRecordKind::kSetup, std::string(size, 'a')),
        StatusIs(absl::StatusCode::kInvalidArgument,
                 HasSubstr(absl::StrCat("not ", size))))
        << size;
  }
  EXPECT_THAT(EncodeFlightRecord(FlightRecordKind::kStats,
                                 std::string(kOversizedBytes, 'a')),
              IsOk());
}

TEST(FlightStreamTest, TheDecoderRefusesATextFrameOfZeroOr4097Bytes) {
  std::string zero = Record(FlightRecordKind::kSetup, "a");
  zero[kLengthOffset] = 0;
  zero.pop_back();
  EXPECT_THAT(DecodeFlightStream(zero),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       AllOf(HasSubstr("frame 1"), HasSubstr("length"))));

  std::string oversized =
      Record(FlightRecordKind::kStats, std::string(kOversizedBytes, 'a')) + "a";
  oversized[kLengthOffset] = 0x01;
  oversized[kLengthOffset + 1] = kOversizedLengthHighByte;
  EXPECT_THAT(DecodeFlightStream(oversized),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       AllOf(HasSubstr("frame 1"), HasSubstr("length"))));
}

TEST(FlightStreamTest, TextRecordCutMidFrameMarksCut) {
  std::string record = PrintEvent(0, "abcdefgh");
  std::string page_frame = EncodeFlightFrame(0, Page(kTime20, record));
  std::string setup_frame =
      Record(FlightRecordKind::kSetup, "uname=test\ncpus=1\n");
  for (size_t len = 1; len < setup_frame.size(); ++len) {
    SCOPED_TRACE(len);
    auto stream = DecodeFlightStream(page_frame + setup_frame.substr(0, len));
    ASSERT_THAT(stream, IsOk());
    EXPECT_TRUE(stream->cut);
    EXPECT_FALSE(stream->setup.has_value());
    EXPECT_THAT(stream->events, ElementsAre(Event(0, kTime20, record)));
  }
}

TEST(FlightStreamTest, RefusesZeroLength) {
  std::string frame = EncodeFlightFrame(0, Page(0, ""));
  frame[kLengthOffset] = 0;
  frame[kLengthOffset + 1] = 0;
  EXPECT_THAT(
      DecodeFlightStream(frame),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("length")));
}

TEST(FlightStreamTest, RefusesLength4097EvenIfThePageIsCut) {
  std::string frame = EncodeFlightFrame(0, Page(0, ""));
  frame[kLengthOffset] = 1;
  EXPECT_THAT(
      DecodeFlightStream(frame),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("length")));
}

TEST(FlightStreamTest, NamesTheOneBasedFrameWhenAPageIsNotDecodable) {
  EXPECT_THAT(DecodeFlightStream(EncodeFlightFrame(0, Page(0, "")) +
                                 EncodeFlightFrame(1, "x")),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       AllOf(HasSubstr("frame 2"), HasSubstr("no header"))));
}

TEST(FlightStreamTest, SumsMissedCountsAndCountsUnknownLossAsOne) {
  std::string stored = Page(0, "", kMissedEvents | kMissedStored);
  stored[kPageDataOffset] = kStoredCount;
  auto stream = DecodeFlightStream(
      EncodeFlightFrame(0, stored) + EncodeFlightFrame(1, stored) +
      EncodeFlightFrame(0, Page(0, "", kMissedEvents)) +
      EncodeFlightFrame(1, Page(0, "", kMissedEvents | kMissedStored)));
  ASSERT_THAT(stream, IsOk());
  EXPECT_EQ(stream->missed_events, 86u);
  EXPECT_THAT(stream->events, IsEmpty());
}

}  // namespace
}  // namespace dcfs::testonly
