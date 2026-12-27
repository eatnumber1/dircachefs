// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/proof/guid_list.h"

#include <cstddef>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace bedrock {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

// The abbreviation of a record of 32-bit numbers under code 20 (the GUID
// list) and under 17 (the hash), as the bitstream format writes them, the
// lowest bit of a byte first.
constexpr std::string_view kGuidList = "01011000100101000011001000000101000";
constexpr std::string_view kHash = "01011000110001000011001000000101000";

constexpr size_t kBitsPerByte = 8;

// The bytes whose bits, the lowest of each first, are `bits`, zeros after.
std::string Bytes(std::string_view bits) {
  std::string bytes((bits.size() + kBitsPerByte - 1) / kBitsPerByte, '\0');
  for (size_t i = 0; i < bits.size(); ++i) {
    if (bits[i] == '1') {
      char &byte = bytes[i / kBitsPerByte];
      byte = static_cast<char>(static_cast<unsigned char>(byte) |
                               (1U << (i % kBitsPerByte)));
    }
  }
  return bytes;
}

TEST(HideGuidListTest, OnlyTheCodeOfTheListChanges) {
  // At every place in a byte: the format aligns no abbreviation.
  std::string before = "1";
  for (size_t shift = 0; shift < kBitsPerByte;
       ++shift, absl::StrAppend(&before, "1")) {
    EXPECT_THAT(HideGuidList(Bytes(absl::StrCat(before, kGuidList, "1101"))),
                IsOkAndHolds(Bytes(absl::StrCat(before, kHash, "1101"))))
        << before;
  }
}

TEST(HideGuidListTest, AModuleWithoutTheListIsRefused) {
  EXPECT_THAT(
      HideGuidList(Bytes(kHash)),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("no GUID")));
  EXPECT_THAT(HideGuidList(""),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

TEST(HideGuidListTest, AListCutShortIsNoList) {
  std::string cut = Bytes(kGuidList);
  cut.pop_back();
  EXPECT_THAT(HideGuidList(cut),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

TEST(HideGuidListTest, TheSameBitsAfterTheListAreLeft) {
  EXPECT_THAT(HideGuidList(Bytes(absl::StrCat(kGuidList, "1", kGuidList))),
              IsOkAndHolds(Bytes(absl::StrCat(kHash, "1", kGuidList))));
}

}  // namespace
}  // namespace bedrock
