// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host-side test of the trace_pipe_raw page decoder, on pages built by hand
// from the format of the pinned kernel (ring_buffer.c, v6.18.59): the worked
// example of the survey of that format (a print event, a TIME_EXTEND and a
// second print event) and each other case the format has.
#include "test/qemu/flight_decoder.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/flight_decoder_test_helpers.h"

namespace dcfs::testonly {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using std::literals::string_view_literals::operator""sv;

// The type_len values of the records that are not data
// (RINGBUF_TYPE_PADDING, _TIME_EXTEND and _TIME_STAMP, ring_buffer.h).
constexpr uint32_t kPadding = 29;
constexpr uint32_t kTimeExtend = 30;
constexpr uint32_t kTimeStamp = 31;

// A record's header word, and a long event's header and length words.
constexpr size_t kWordBytes = 4;
constexpr size_t kLongHeaderBytes = 2 * kWordBytes;
// What a padding record's length word counts: itself and 8 bytes of filler.
constexpr size_t kPaddingFillerBytes = 8;
constexpr uint32_t kPaddingLength = kWordBytes + kPaddingFillerBytes;
// The payload of a long event the tests build, and the bytes of a stored
// count (a little-endian u64 after the committed bytes).
constexpr size_t kLongPayloadBytes = 120;
constexpr size_t kStoredCountBytes = 8;
constexpr unsigned kByteBits = 8;
constexpr uint64_t kByteMask = 0xff;

// The page stamps the tests start from.
constexpr uint64_t kStamp5 = 5;
constexpr uint64_t kStamp7 = 7;
constexpr uint64_t kStamp10 = 10;
constexpr uint64_t kStamp50 = 50;
constexpr uint64_t kStamp100 = 100;

// The deltas and stamps of the time records the tests build.
constexpr uint32_t kExtendDelta = 7;
constexpr uint32_t kDiscardedPaddingDelta = 5;
constexpr uint32_t kShortExtendDelta = 3;
constexpr uint32_t kDiscardedExtendDelta = 4;
constexpr uint32_t kStampLow27 = 9;
constexpr uint32_t kOneStampLow27 = 1000;
constexpr uint32_t kTwoStampLow27 = 2000;
constexpr uint32_t kBelowLow27 = 100;
constexpr uint64_t kBelowRunning = 5000;
// The width of a TIME_STAMP.
constexpr unsigned kStampBits = 59;
// The counts a page stores after its records, as the tests read them back.
constexpr uint64_t kMissedCount42 = 42;
constexpr uint64_t kMissedCount7 = 7;

// Stores `value` little-endian at `at` in `bytes`.
void StoreU64(std::string &bytes, size_t at, uint64_t value) {
  for (size_t i = 0; i < kStoredCountBytes; ++i) {
    bytes[at + i] = static_cast<char>((value >> (kByteBits * i)) & kByteMask);
  }
}

TEST(FlightDecoderTest, DecodesTheWorkedExample) {
  std::string records = PrintEvent(0, "hello\n\0\0"sv);
  PutU32(records,
         Header(kTimeExtend, kExtendDelta));  // TIME_EXTEND: (1 << 27) + 7
  PutU32(records, 1);
  records += PrintEvent(0, "world\n\0\0"sv);
  ASSERT_EQ(records.size(), 64u);
  absl::StatusOr<FlightPage> page = DecodeFlightPage(Page(kStamp100, records));
  ASSERT_THAT(page, IsOk());
  EXPECT_EQ(page->time_stamp, 100u);
  EXPECT_FALSE(page->missed_events);
  ASSERT_EQ(page->events.size(), 2u);
  EXPECT_EQ(page->events[0].timestamp, 100u);
  EXPECT_EQ(page->events[1].timestamp, 100u + (1u << 27) + 7u);
  EXPECT_EQ(static_cast<uint8_t>(page->events[0].payload[0]), 5);
  EXPECT_THAT(page->events[0].payload, HasSubstr("hello\n"));
  EXPECT_THAT(page->events[1].payload, HasSubstr("world\n"));
  EXPECT_EQ(page->events[0].payload.size(), 24u);
}

TEST(FlightDecoderTest, AddsEachEventsDeltaToTheRunningStamp) {
  std::string records;
  for (uint32_t delta : {0u, 1u, 3u, 1u}) {
    records += PrintEvent(delta, "abcdefg\0"sv);
  }
  absl::StatusOr<FlightPage> page = DecodeFlightPage(Page(kStamp50, records));
  ASSERT_THAT(page, IsOk());
  ASSERT_EQ(page->events.size(), 4u);
  EXPECT_THAT(page->events, ElementsAre(Field(&FlightEvent::timestamp, 50u),
                                        Field(&FlightEvent::timestamp, 51u),
                                        Field(&FlightEvent::timestamp, 54u),
                                        Field(&FlightEvent::timestamp, 55u)));
}

TEST(FlightDecoderTest, ALongEventCarriesItsLengthInTheFirstWord) {
  // type_len 0: array[0] is the payload length plus its own 4 bytes, the
  // payload starts 8 bytes in (ring_buffer.c:214-216, 304-305).
  std::string records;
  PutU32(records, Header(0, 2));
  PutU32(records, kWordBytes + kLongPayloadBytes);
  records += std::string(kLongPayloadBytes, 'x');
  absl::StatusOr<FlightPage> page = DecodeFlightPage(Page(kStamp10, records));
  ASSERT_THAT(page, IsOk());
  ASSERT_EQ(page->events.size(), 1u);
  EXPECT_EQ(page->events[0].timestamp, 12u);
  EXPECT_EQ(page->events[0].payload, std::string(120, 'x'));
}

TEST(FlightDecoderTest, PaddingWithADeltaIsSkippedAndKeepsTheStamp) {
  std::string records = PrintEvent(0, "first\n\0\0"sv);
  PutU32(
      records,
      Header(
          kPadding,
          kDiscardedPaddingDelta));  // a discarded event: PADDING, delta != 0
  // array[0] is everything after the 4-byte header, itself included
  // (ring_buffer.c:3645-3650): its own 4 bytes and 8 more.
  PutU32(records, kPaddingLength);
  records += std::string(kPaddingFillerBytes, '\0');
  records += PrintEvent(2, "second\n\0"sv);
  absl::StatusOr<FlightPage> page = DecodeFlightPage(Page(kStamp100, records));
  ASSERT_THAT(page, IsOk());
  ASSERT_EQ(page->events.size(), 2u);
  EXPECT_EQ(page->events[1].timestamp, 102u);
}

TEST(FlightDecoderTest, PaddingWithNoDeltaEndsThePage) {
  std::string records = PrintEvent(0, "only\n\0\0\0"sv);
  PutU32(records, Header(kPadding, 0));
  records += std::string(kPaddingFillerBytes, '\0');
  absl::StatusOr<FlightPage> page = DecodeFlightPage(Page(1, records));
  ASSERT_THAT(page, IsOk());
  EXPECT_EQ(page->events.size(), 1u);
}

TEST(FlightDecoderTest, AnAbsoluteTimeStampReplacesTheRunningStamp) {
  std::string records = PrintEvent(0, "a\n\0\0\0\0\0\0"sv);
  PutU32(records,
         Header(kTimeStamp, kStampLow27));  // TIME_STAMP: (2 << 27) + 9
  PutU32(records, 2);
  records += PrintEvent(0, "b\n\0\0\0\0\0\0"sv);
  absl::StatusOr<FlightPage> page = DecodeFlightPage(Page(kStamp5, records));
  ASSERT_THAT(page, IsOk());
  ASSERT_EQ(page->events.size(), 2u);
  EXPECT_EQ(page->events[0].timestamp, 5u);
  EXPECT_EQ(page->events[1].timestamp, (2u << 27) + 9u);
}

TEST(FlightDecoderTest, ReadsTheStoredCountOfMissedEvents) {
  std::string records = PrintEvent(0, "a\n\0\0\0\0\0\0"sv);
  std::string page_bytes = Page(1, records, kMissedEvents | kMissedStored);
  // The kernel stores the count right after the committed bytes.
  StoreU64(page_bytes, kHeaderBytes + records.size(), kMissedCount42);
  absl::StatusOr<FlightPage> page = DecodeFlightPage(page_bytes);
  ASSERT_THAT(page, IsOk());
  EXPECT_TRUE(page->missed_events);
  EXPECT_EQ(page->missed_count, 42u);
  EXPECT_EQ(page->events.size(), 1u);
}

TEST(FlightDecoderTest, MissedEventsWithoutAStoredCountHaveNone) {
  absl::StatusOr<FlightPage> page = DecodeFlightPage(
      Page(1, PrintEvent(0, "a\n\0\0\0\0\0\0"sv), kMissedEvents));
  ASSERT_THAT(page, IsOk());
  EXPECT_TRUE(page->missed_events);
  EXPECT_EQ(page->missed_count, 0u);
}

TEST(FlightDecoderTest, AnEmptyPageHasNoEvents) {
  absl::StatusOr<FlightPage> page = DecodeFlightPage(Page(kStamp7, ""));
  ASSERT_THAT(page, IsOk());
  EXPECT_EQ(page->time_stamp, 7u);
  EXPECT_TRUE(page->events.empty());
}

TEST(FlightDecoderTest, RefusesAPageThatIsTooShort) {
  EXPECT_THAT(DecodeFlightPage(std::string(8, '\0')),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(FlightDecoderTest, RefusesACommitPastTheEndOfThePage) {
  std::string p;
  PutU64(p, 1);
  PutU64(p, kPageSize);  // more than the page holds after its header
  p.resize(kPageSize, '\0');
  EXPECT_THAT(DecodeFlightPage(p),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(FlightDecoderTest, RefusesARecordThatRunsPastTheCommittedBytes) {
  std::string records = PrintEvent(0, "a\n\0\0\0\0\0\0"sv);
  records.resize(records.size() -
                 kWordBytes);  // the last word of the event is cut
  EXPECT_THAT(DecodeFlightPage(Page(1, records)),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

// A page whose records are `records` and whose commit word is `commit`, for
// pages the kernel could not write.
std::string RawPage(uint64_t time_stamp, uint64_t commit,
                    const std::string &records) {
  std::string p;
  PutU64(p, time_stamp);
  PutU64(p, commit);
  p += records;
  p.resize(kPageSize, '\0');
  return p;
}

// One long event (type_len 0) of `total` bytes in all: its header, its length
// word (which counts itself) and the payload.
std::string LongEvent(size_t total) {
  std::string e;
  PutU32(e, Header(0, 0));
  PutU32(e, static_cast<uint32_t>(total - kWordBytes));
  e += std::string(total - kLongHeaderBytes, 'p');
  return e;
}

constexpr size_t kCapacity = kPageSize - kHeaderBytes;  // 4080

// A padding record's length word that is more than the 8 committed bytes of
// the page it is in, yet under the page's capacity: a decoder that checks the
// length against the capacity instead of the committed bytes would accept it.
constexpr uint32_t kPastCommittedUnderCapacity = 100;
static_assert(kPastCommittedUnderCapacity > kLongHeaderBytes &&
                  kPastCommittedUnderCapacity < kCapacity,
              "must exceed the committed bytes and fit the capacity");

TEST(FlightDecoderTest, AcceptsACommitThatFillsThePageAndRefusesOneMore) {
  absl::StatusOr<FlightPage> full =
      DecodeFlightPage(Page(1, LongEvent(kCapacity)));
  ASSERT_THAT(full, IsOk());
  ASSERT_EQ(full->events.size(), 1u);
  EXPECT_EQ(full->events[0].payload.size(), kCapacity - kLongHeaderBytes);
  EXPECT_THAT(DecodeFlightPage(RawPage(1, kCapacity + 1, "")),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(FlightDecoderTest, AFirstTimeExtendAddsToThePageStamp) {
  std::string records;
  PutU32(records, Header(kTimeExtend, kShortExtendDelta));
  PutU32(records, 0);
  records += PrintEvent(0, "a\n\0\0\0\0\0\0"sv);
  absl::StatusOr<FlightPage> page = DecodeFlightPage(Page(kStamp100, records));
  ASSERT_THAT(page, IsOk());
  ASSERT_EQ(page->events.size(), 1u);
  EXPECT_EQ(page->events[0].timestamp, 103u);
}

TEST(FlightDecoderTest, ATimeExtendBeforeDiscardedPaddingStillCounts) {
  // rb_event_discard turns the data event after a time record into padding
  // (ring_buffer.c:4095-4106); the time record keeps its effect.
  std::string records;
  PutU32(records, Header(kTimeExtend, kDiscardedExtendDelta));
  PutU32(records, 0);
  PutU32(records, Header(kPadding, 1));
  PutU32(records, kPaddingLength);
  records += std::string(kPaddingFillerBytes, '\0');
  records += PrintEvent(2, "a\n\0\0\0\0\0\0"sv);
  absl::StatusOr<FlightPage> page = DecodeFlightPage(Page(kStamp100, records));
  ASSERT_THAT(page, IsOk());
  ASSERT_EQ(page->events.size(), 1u);
  EXPECT_EQ(page->events[0].timestamp, 106u);
}

// A TIME_STAMP is 59 bits; the top 5 come from the running stamp when it has
// them (rb_fix_abs_ts, ring_buffer.c:758-767).
std::string AbsoluteStampPage(uint64_t running, uint32_t low27) {
  std::string records;
  PutU32(records, Header(kTimeStamp, low27));
  PutU32(records, 0);
  records += PrintEvent(0, "a\n\0\0\0\0\0\0"sv);
  return Page(running, records);
}

TEST(FlightDecoderTest, AnAbsoluteStampTakesTheTopBitsOfTheRunningStamp) {
  absl::StatusOr<FlightPage> page = DecodeFlightPage(
      AbsoluteStampPage((1ULL << kStampBits) | kOneStampLow27, kTwoStampLow27));
  ASSERT_THAT(page, IsOk());
  ASSERT_EQ(page->events.size(), 1u);
  EXPECT_EQ(page->events[0].timestamp, (1ULL << 59) | 2000);
}

TEST(FlightDecoderTest, AnAbsoluteStampBelowTheRunningStampWrapsTheTopBits) {
  absl::StatusOr<FlightPage> page = DecodeFlightPage(
      AbsoluteStampPage((1ULL << kStampBits) | kBelowRunning, kBelowLow27));
  ASSERT_THAT(page, IsOk());
  ASSERT_EQ(page->events.size(), 1u);
  EXPECT_EQ(page->events[0].timestamp, (2ULL << 59) | 100);
}

TEST(FlightDecoderTest, ReadsAStoredCountThatFitsExactly) {
  // The count needs 8 bytes after the committed ones (ring_buffer.c:6893).
  std::string page_bytes =
      Page(1, LongEvent(kCapacity - kLongHeaderBytes), kMissedStored);
  StoreU64(page_bytes, kHeaderBytes + kCapacity - kLongHeaderBytes,
           kMissedCount7);
  absl::StatusOr<FlightPage> page = DecodeFlightPage(page_bytes);
  ASSERT_THAT(page, IsOk());
  EXPECT_EQ(page->missed_count, 7u);
}

TEST(FlightDecoderTest, RefusesAStoredCountThatDoesNotFit) {
  EXPECT_THAT(DecodeFlightPage(RawPage(1, (kCapacity - 7) | kMissedStored, "")),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("cut")));
}

TEST(FlightDecoderTest, RefusesRecordsThatAreCutOrTooShort) {
  std::string header_only;
  PutU32(header_only, Header(kPadding, 1));
  EXPECT_THAT(DecodeFlightPage(Page(1, header_only)),
              StatusIs(absl::StatusCode::kInvalidArgument));
  std::string time_cut;
  PutU32(time_cut, Header(kTimeExtend, 1));
  EXPECT_THAT(DecodeFlightPage(Page(1, time_cut)),
              StatusIs(absl::StatusCode::kInvalidArgument));
  std::string long_cut;
  PutU32(long_cut, Header(0, 0));
  EXPECT_THAT(DecodeFlightPage(Page(1, long_cut)),
              StatusIs(absl::StatusCode::kInvalidArgument));
  std::string long_short;
  PutU32(long_short, Header(0, 0));
  PutU32(long_short, 2);  // 4 + 2 bytes in all: less than the 8 of a header
  EXPECT_THAT(DecodeFlightPage(Page(1, long_short)),
              StatusIs(absl::StatusCode::kInvalidArgument));
  std::string padding_long;
  PutU32(padding_long, Header(kPadding, 1));
  PutU32(padding_long, kPastCommittedUnderCapacity);
  EXPECT_THAT(DecodeFlightPage(Page(1, padding_long)),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

}  // namespace
}  // namespace dcfs::testonly
