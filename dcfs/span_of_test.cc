// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/span_of.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;

struct Head {
  uint32_t first;
  uint16_t second;
};

constexpr uint32_t kFirst = 0x01020304;
constexpr uint16_t kSecond = 0x0506;
constexpr size_t kOffset = 3;  // a record is not aligned for its struct
constexpr char kFill = 7;
constexpr char kRest = 99;
constexpr char kLow = 1;
constexpr int kChanged = 9;
constexpr std::array<int, 4> kValues = {1, 2, 3, 4};
constexpr size_t kPrefix = 3;
constexpr size_t kTail = 4;

TEST(SpanOfTest, IsTheElementsAtThePointer) {
  std::array<int, kTail> values = kValues;
  std::span<int> span = SpanOf(values.data(), kPrefix);
  EXPECT_THAT(span, ElementsAre(kValues[0], kValues[1], kValues[2]));
  span[1] = kChanged;
  EXPECT_EQ(values[1], kChanged);
}

TEST(SpanOfTest, ANullPointerWithNothingIsEmpty) {
  EXPECT_TRUE(SpanOf<char>(nullptr, 0).empty());
}

TEST(BlobOfTest, IsTheTextsBytesWithoutASign) {
  constexpr uint8_t kHigh = 0xff;
  EXPECT_THAT(BlobOf(std::string_view("a\0\xff", 3)),
              ElementsAre('a', 0, kHigh));
  EXPECT_TRUE(BlobOf("").empty());
}

TEST(LoadStoreTest, StoreThenLoadGivesTheValueBack) {
  std::vector<char> bytes(sizeof(Head) + kOffset);
  Store(std::span<char>(bytes).subspan(kOffset),
        Head{.first = kFirst, .second = kSecond});
  Head head = Load<Head>(std::span<const char>(bytes).subspan(kOffset));
  EXPECT_EQ(head.first, kFirst);
  EXPECT_EQ(head.second, kSecond);
}

TEST(LoadStoreTest, LoadReadsOnlySizeofTBytes) {
  std::vector<char> bytes = {kLow, 0, 0, 0, kRest, kRest, kRest, kRest};
  EXPECT_EQ(Load<uint32_t>(bytes), uint32_t{kLow});
  EXPECT_EQ(
      Load<uint8_t>(std::span<const char>(bytes).subspan(sizeof(uint32_t))),
      static_cast<uint8_t>(kRest));
}

TEST(LoadStoreTest, StoreWritesOnlySizeofTBytes) {
  std::vector<char> bytes(sizeof(uint16_t) + kTail, kFill);
  Store(std::span<char>(bytes), uint16_t{0});
  EXPECT_THAT(bytes, ElementsAre(0, 0, kFill, kFill, kFill, kFill));
}

}  // namespace
}  // namespace dcfs
