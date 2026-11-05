// SPDX-License-Identifier: MIT
#include "test/qemu/flight_stream.h"

#include <cstddef>
#include <cstdint>
#include <string>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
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
constexpr size_t kReservedLastOffset = 11;
constexpr size_t kPageDataOffset = 16;
// A record's header (flight_decoder.h) is 4 bytes; the payload follows it.
constexpr size_t kRecordHeaderBytes = 4;

auto Event(uint16_t cpu, uint64_t timestamp, const std::string &record) {
  return AllOf(
      Field(&FlightFrameEvent::cpu, cpu),
      Field(&FlightFrameEvent::timestamp, timestamp),
      Field(&FlightFrameEvent::payload, record.substr(kRecordHeaderBytes)));
}

TEST(FlightStreamTest, MergesTwoCpusByCounterThenCpuThenArrival) {
  std::string a = PrintEvent(0, "aaaaaaaa");
  std::string b = PrintEvent(0, "bbbbbbbb");
  std::string c = PrintEvent(0, "cccccccc");
  std::string d = PrintEvent(2, "dddddddd");
  auto stream = DecodeFlightStream(
      EncodeFlightFrame(2, Page(10, a + b + d)) +
      EncodeFlightFrame(1, Page(9, c + PrintEvent(1, "cccccccc"))) +
      EncodeFlightFrame(2, Page(10, c)));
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
  std::string frame = EncodeFlightFrame(7, Page(20, record));
  for (size_t length = 1; length < frame.size(); ++length) {
    SCOPED_TRACE(length);
    auto stream = DecodeFlightStream(frame + frame.substr(0, length));
    ASSERT_THAT(stream, IsOk());
    EXPECT_TRUE(stream->cut);
    EXPECT_THAT(stream->events, ElementsAre(Event(7, 20, record)));
  }
}

TEST(FlightStreamTest, EncodesTheSpecifiedLittleEndianHeaderAndExactPage) {
  std::string page = Page(1, "");
  page.resize(16);
  EXPECT_EQ(EncodeFlightFrame(0xabcd, page),
            std::string("FLT1\xcd\xab\x10\0\0\0\0\0", 12) + page);
  auto stream = DecodeFlightStream(EncodeFlightFrame(0xabcd, page));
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

TEST(FlightStreamTest, RefusesNonzeroReserved) {
  std::string frame = EncodeFlightFrame(0, Page(0, ""));
  frame[kReservedLastOffset] = 1;
  EXPECT_THAT(
      DecodeFlightStream(frame),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("reserved")));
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
  stored[kPageDataOffset] = 42;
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
