// SPDX-License-Identifier: MIT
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

namespace dcfs::testonly {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;

constexpr size_t kPageSize = 4096;
constexpr size_t kHeaderBytes = 16;
constexpr uint64_t kMissedEvents = 1ULL << 31;
constexpr uint64_t kMissedStored = 1ULL << 30;

void PutU32(std::string &s, uint32_t v) {
  for (int i = 0; i < 4; ++i)
    s.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}

void PutU64(std::string &s, uint64_t v) {
  for (int i = 0; i < 8; ++i)
    s.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}

// A record header: type_len in the low 5 bits, time_delta in the high 27.
uint32_t Header(uint32_t type_len, uint32_t time_delta) {
  return type_len | (time_delta << 5);
}

// A print event (trace_marker, type 5) of 6 words: the trace_entry (8 bytes),
// the ip (8 bytes) and 8 bytes of text, as in the survey's example.
std::string PrintEvent(uint32_t time_delta, std::string_view text8) {
  std::string e;
  PutU32(e, Header(6, time_delta));
  e.push_back(5);
  e.push_back(0);                    // type 5, as a u16
  e.push_back(0);                    // flags
  e.push_back(0);                    // preempt count
  PutU32(e, 1234);                   // pid
  PutU64(e, 0xffffffff81302010ULL);  // ip
  e += std::string(text8);
  return e;
}

// A page: the header and `records`, committed as is, zero filled.
std::string Page(uint64_t time_stamp, const std::string &records,
                 uint64_t commit_flags = 0) {
  std::string p;
  PutU64(p, time_stamp);
  PutU64(p, records.size() | commit_flags);
  p += records;
  p.resize(kPageSize, '\0');
  return p;
}

TEST(FlightDecoderTest, DecodesTheWorkedExample) {
  std::string records = PrintEvent(0, std::string_view("hello\n\0\0", 8));
  PutU32(records, Header(30, 7));  // TIME_EXTEND: (1 << 27) + 7
  PutU32(records, 1);
  records += PrintEvent(0, std::string_view("world\n\0\0", 8));
  ASSERT_EQ(records.size(), 64u);
  absl::StatusOr<FlightPage> page = DecodeFlightPage(Page(100, records));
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
    records += PrintEvent(delta, std::string_view("abcdefg\0", 8));
  }
  absl::StatusOr<FlightPage> page = DecodeFlightPage(Page(50, records));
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
  PutU32(records, 4 + 120);
  records += std::string(120, 'x');
  absl::StatusOr<FlightPage> page = DecodeFlightPage(Page(10, records));
  ASSERT_THAT(page, IsOk());
  ASSERT_EQ(page->events.size(), 1u);
  EXPECT_EQ(page->events[0].timestamp, 12u);
  EXPECT_EQ(page->events[0].payload, std::string(120, 'x'));
}

TEST(FlightDecoderTest, PaddingWithADeltaIsSkippedAndKeepsTheStamp) {
  std::string records = PrintEvent(0, std::string_view("first\n\0\0", 8));
  PutU32(records, Header(29, 5));  // a discarded event: PADDING, delta != 0
  // array[0] is everything after the 4-byte header, itself included
  // (ring_buffer.c:3645-3650): its own 4 bytes and 8 more.
  PutU32(records, 12);
  records += std::string(8, '\0');
  records += PrintEvent(2, std::string_view("second\n\0", 8));
  absl::StatusOr<FlightPage> page = DecodeFlightPage(Page(100, records));
  ASSERT_THAT(page, IsOk());
  ASSERT_EQ(page->events.size(), 2u);
  EXPECT_EQ(page->events[1].timestamp, 102u);
}

TEST(FlightDecoderTest, PaddingWithNoDeltaEndsThePage) {
  std::string records = PrintEvent(0, std::string_view("only\n\0\0\0", 8));
  PutU32(records, Header(29, 0));
  records += std::string(8, '\0');
  absl::StatusOr<FlightPage> page = DecodeFlightPage(Page(1, records));
  ASSERT_THAT(page, IsOk());
  EXPECT_EQ(page->events.size(), 1u);
}

TEST(FlightDecoderTest, AnAbsoluteTimeStampReplacesTheRunningStamp) {
  std::string records = PrintEvent(0, std::string_view("a\n\0\0\0\0\0\0", 8));
  PutU32(records, Header(31, 9));  // TIME_STAMP: (2 << 27) + 9
  PutU32(records, 2);
  records += PrintEvent(0, std::string_view("b\n\0\0\0\0\0\0", 8));
  absl::StatusOr<FlightPage> page = DecodeFlightPage(Page(5, records));
  ASSERT_THAT(page, IsOk());
  ASSERT_EQ(page->events.size(), 2u);
  EXPECT_EQ(page->events[0].timestamp, 5u);
  EXPECT_EQ(page->events[1].timestamp, (2u << 27) + 9u);
}

TEST(FlightDecoderTest, ReadsTheStoredCountOfMissedEvents) {
  std::string records = PrintEvent(0, std::string_view("a\n\0\0\0\0\0\0", 8));
  std::string page_bytes = Page(1, records, kMissedEvents | kMissedStored);
  // The kernel stores the count right after the committed bytes.
  for (int i = 0; i < 8; ++i) {
    page_bytes[kHeaderBytes + records.size() + i] =
        static_cast<char>((uint64_t{42} >> (8 * i)) & 0xff);
  }
  absl::StatusOr<FlightPage> page = DecodeFlightPage(page_bytes);
  ASSERT_THAT(page, IsOk());
  EXPECT_TRUE(page->missed_events);
  EXPECT_EQ(page->missed_count, 42u);
  EXPECT_EQ(page->events.size(), 1u);
}

TEST(FlightDecoderTest, MissedEventsWithoutAStoredCountHaveNone) {
  absl::StatusOr<FlightPage> page = DecodeFlightPage(Page(
      1, PrintEvent(0, std::string_view("a\n\0\0\0\0\0\0", 8)), kMissedEvents));
  ASSERT_THAT(page, IsOk());
  EXPECT_TRUE(page->missed_events);
  EXPECT_EQ(page->missed_count, 0u);
}

TEST(FlightDecoderTest, AnEmptyPageHasNoEvents) {
  absl::StatusOr<FlightPage> page = DecodeFlightPage(Page(7, ""));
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
  std::string records = PrintEvent(0, std::string_view("a\n\0\0\0\0\0\0", 8));
  records.resize(records.size() - 4);  // the last word of the event is cut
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
  PutU32(e, static_cast<uint32_t>(total - 4));
  e += std::string(total - 8, 'p');
  return e;
}

constexpr size_t kCapacity = kPageSize - kHeaderBytes;  // 4080

TEST(FlightDecoderTest, AcceptsACommitThatFillsThePageAndRefusesOneMore) {
  absl::StatusOr<FlightPage> full =
      DecodeFlightPage(Page(1, LongEvent(kCapacity)));
  ASSERT_THAT(full, IsOk());
  ASSERT_EQ(full->events.size(), 1u);
  EXPECT_EQ(full->events[0].payload.size(), kCapacity - 8);
  EXPECT_THAT(DecodeFlightPage(RawPage(1, kCapacity + 1, "")),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(FlightDecoderTest, AFirstTimeExtendAddsToThePageStamp) {
  std::string records;
  PutU32(records, Header(30, 3));
  PutU32(records, 0);
  records += PrintEvent(0, std::string_view("a\n\0\0\0\0\0\0", 8));
  absl::StatusOr<FlightPage> page = DecodeFlightPage(Page(100, records));
  ASSERT_THAT(page, IsOk());
  ASSERT_EQ(page->events.size(), 1u);
  EXPECT_EQ(page->events[0].timestamp, 103u);
}

TEST(FlightDecoderTest, ATimeExtendBeforeDiscardedPaddingStillCounts) {
  // rb_event_discard turns the data event after a time record into padding
  // (ring_buffer.c:4095-4106); the time record keeps its effect.
  std::string records;
  PutU32(records, Header(30, 4));
  PutU32(records, 0);
  PutU32(records, Header(29, 1));
  PutU32(records, 12);
  records += std::string(8, '\0');
  records += PrintEvent(2, std::string_view("a\n\0\0\0\0\0\0", 8));
  absl::StatusOr<FlightPage> page = DecodeFlightPage(Page(100, records));
  ASSERT_THAT(page, IsOk());
  ASSERT_EQ(page->events.size(), 1u);
  EXPECT_EQ(page->events[0].timestamp, 106u);
}

// A TIME_STAMP is 59 bits; the top 5 come from the running stamp when it has
// them (rb_fix_abs_ts, ring_buffer.c:758-767).
std::string AbsoluteStampPage(uint64_t running, uint32_t low27) {
  std::string records;
  PutU32(records, Header(31, low27));
  PutU32(records, 0);
  records += PrintEvent(0, std::string_view("a\n\0\0\0\0\0\0", 8));
  return Page(running, records);
}

TEST(FlightDecoderTest, AnAbsoluteStampTakesTheTopBitsOfTheRunningStamp) {
  absl::StatusOr<FlightPage> page =
      DecodeFlightPage(AbsoluteStampPage((1ULL << 59) | 1000, 2000));
  ASSERT_THAT(page, IsOk());
  ASSERT_EQ(page->events.size(), 1u);
  EXPECT_EQ(page->events[0].timestamp, (1ULL << 59) | 2000);
}

TEST(FlightDecoderTest, AnAbsoluteStampBelowTheRunningStampWrapsTheTopBits) {
  absl::StatusOr<FlightPage> page =
      DecodeFlightPage(AbsoluteStampPage((1ULL << 59) | 5000, 100));
  ASSERT_THAT(page, IsOk());
  ASSERT_EQ(page->events.size(), 1u);
  EXPECT_EQ(page->events[0].timestamp, (2ULL << 59) | 100);
}

TEST(FlightDecoderTest, ReadsAStoredCountThatFitsExactly) {
  // The count needs 8 bytes after the committed ones (ring_buffer.c:6893).
  std::string page_bytes = Page(1, LongEvent(kCapacity - 8), kMissedStored);
  const size_t at = kHeaderBytes + kCapacity - 8;
  for (int i = 0; i < 8; ++i) {
    page_bytes[at + i] = static_cast<char>((uint64_t{7} >> (8 * i)) & 0xff);
  }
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
  PutU32(header_only, Header(29, 1));
  EXPECT_THAT(DecodeFlightPage(Page(1, header_only)),
              StatusIs(absl::StatusCode::kInvalidArgument));
  std::string time_cut;
  PutU32(time_cut, Header(30, 1));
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
  PutU32(padding_long, Header(29, 1));
  PutU32(padding_long, 100);  // more than the page holds committed
  EXPECT_THAT(DecodeFlightPage(Page(1, padding_long)),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

}  // namespace
}  // namespace dcfs::testonly
