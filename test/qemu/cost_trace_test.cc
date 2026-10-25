// SPDX-License-Identifier: MIT
#include "test/qemu/cost_trace.h"

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/status_matchers.h"
#include "absl/strings/escaping.h"
#include "absl/strings/str_cat.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::cost {
namespace {

using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

// Binary encodings from include/linux/ring_buffer.h and events/header_page.
void Append(std::string &out, uint64_t value, unsigned int bytes = 4) {
  for (unsigned int i = 0; i < bytes; ++i) {
    out.push_back(static_cast<char>((value >> (8 * i)) & 255));
  }
}

TraceFormat Header() {
  // Chosen fixture capacity, independent of the runtime kernel's page size.
  return {.fields = {
              {"timestamp", {0, 8}}, {"commit", {8, 8}}, {"data", {16, 512}}}};
}

std::string Page(std::string records) {
  std::string page;
  Append(page, 100, 8);
  Append(page, records.size(), 8);
  page += records;
  page.resize(16 + 512, '\0');
  return page;
}

TEST(CostTraceTest, DecodesShortLongPaddingAndBothTimestampRecords) {
  std::string records;
  Append(records, 2 | (3 << 5));  // short record, 8 payload bytes, delta 3
  Append(records, 42, 8);
  Append(records, 30 | (7 << 5));  // time extension: delta = 2^27 + 7
  Append(records, 1);
  Append(records, 0 | (2 << 5));  // explicit length includes its own u32
  Append(records, 12);
  Append(records, 43, 8);
  Append(records, 29 | (1 << 5));  // discarded record, no timestamp advance
  Append(records, 4);
  Append(records, 31 | (9 << 5));  // absolute timestamp = 9
  Append(records, 0);
  Append(records, 2 | (1 << 5));
  Append(records, 44, 8);
  Append(records, 29);  // null page-tail padding
  ASSERT_OK_AND_ASSIGN(auto events, ReadTracePage(Page(records), Header()));
  ASSERT_EQ(events.size(), 3);
  EXPECT_EQ(events[0].timestamp, 103);
  EXPECT_EQ(events[1].timestamp, 103 + (uint64_t{1} << 27) + 7 + 2);
  EXPECT_EQ(events[2].timestamp, 10);
  EXPECT_EQ(events[0].payload.size(), 8);
  EXPECT_EQ(events[1].payload[0], 43);
}

TEST(CostTraceTest, RejectsLostAndTruncatedRecords) {
  EXPECT_THAT(ReadTracePage("short", Header()),
              StatusIs(absl::StatusCode::kInvalidArgument));
  std::string lost;
  Append(lost, 0, 8);
  Append(lost, uint64_t{1} << 31, 8);  // RB_MISSED_EVENTS
  lost.resize(16 + 512, '\0');
  EXPECT_THAT(ReadTracePage(lost, Header()),
              StatusIs(absl::StatusCode::kInvalidArgument));
  for (uint32_t word : {0U, 28U, 30U}) {
    std::string record;
    Append(record, word);
    EXPECT_THAT(ReadTracePage(Page(record), Header()),
                StatusIs(absl::StatusCode::kInvalidArgument));
  }
  EXPECT_THAT(ReadTracePage(Page(""), {}),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

std::string Format() {
  // Deliberately packed offsets: readers must use format, not C++ alignment.
  return "name: file_open\nID: 11\n"
         "field:unsigned short common_type; offset:0; size:2; signed:0;\n"
         "field:int common_pid; offset:4; size:4; signed:1;\n"
         "field:u32 dev; offset:16; size:4; signed:0;\n"
         "field:u64 ino; offset:20; size:8; signed:0;\n"
         "field:__data_loc char[] name; offset:28; size:4; signed:0;\n";
}

std::string FilePayload(std::string_view name) {
  std::string result;
  Append(result, 11);
  Append(result, 10);
  Append(result, 0, 8);  // probe IP
  Append(result, 265289744);
  Append(result, 22, 8);
  Append(result, 32 | ((name.size() + 1) << 16));
  result += name;
  result.push_back('\0');
  return result;
}

TEST(CostTraceTest, FilenameBytesCannotSplitOrForgeEvents) {
  ASSERT_OK_AND_ASSIGN(auto format, ReadTraceFormat(Format()));
  std::string name = "a\n\"\xff task-10 [000] ..... 0: bio_queue: bogus-shm";
  ASSERT_OK_AND_ASSIGN(
      auto trace,
      CanonicalTrace({{.timestamp = 1, .payload = FilePayload(name)}},
                     {{11, format}}));
  EXPECT_THAT(trace, HasSubstr("name_hex=" + absl::BytesToHexString(name)));
  EXPECT_EQ(trace.find('\n'), trace.size() - 1);
  EXPECT_EQ(format.fields.at("ino").offset, 20);
}

TEST(CostTraceTest, MergesCpuRecordsByEventOrderNotElapsedDuration) {
  ASSERT_OK_AND_ASSIGN(auto format, ReadTraceFormat(Format()));
  ASSERT_OK_AND_ASSIGN(
      auto trace,
      CanonicalTrace({{.timestamp = 20, .payload = FilePayload("later")},
                      {.timestamp = 10, .payload = FilePayload("earlier")}},
                     {{11, format}}));
  EXPECT_LT(trace.find(absl::BytesToHexString("earlier")),
            trace.find(absl::BytesToHexString("later")));
}

TEST(CostTraceTest, RejectsBadFormatsAndPayloads) {
  for (std::string_view text : {"ID: invalid", "field:u32 dev; size:4;",
                                "field:u32 dev; offset:0; size:invalid;"}) {
    EXPECT_THAT(ReadTraceFormat(text),
                StatusIs(absl::StatusCode::kInvalidArgument));
  }
  ASSERT_OK_AND_ASSIGN(auto format, ReadTraceFormat(Format()));
  EXPECT_THAT(
      CanonicalTrace({{.timestamp = 0, .payload = FilePayload("x")}}, {}),
      StatusIs(absl::StatusCode::kInvalidArgument));
  std::string unterminated = FilePayload("x");
  unterminated.pop_back();
  for (std::string data : {std::string(1, '\0'), unterminated}) {
    EXPECT_THAT(
        CanonicalTrace({{.timestamp = 0, .payload = data}}, {{11, format}}),
        StatusIs(absl::StatusCode::kInvalidArgument));
  }
  format.fields["ino"].size = 3;
  EXPECT_THAT(CanonicalTrace({{.timestamp = 0, .payload = FilePayload("x")}},
                             {{11, format}}),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

}  // namespace
}  // namespace dcfs::cost
