// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The kernel command-line word of `bazel test --test_filter` for a guest.
#include "test/qemu/gtest_filter_word.h"

#include <optional>
#include <string>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using absl_testing::IsOkAndHolds;
using absl_testing::StatusIs;
using testing::HasSubstr;

TEST(GuestFilterWordTest, NoFilterIsNoWord) {
  EXPECT_THAT(GuestFilterWord(std::nullopt, false), IsOkAndHolds(""));
  EXPECT_THAT(GuestFilterWord("", false), IsOkAndHolds(""));
  EXPECT_THAT(GuestFilterWord(std::nullopt, true), IsOkAndHolds(""));
  EXPECT_THAT(GuestFilterWord("", true), IsOkAndHolds(""));
}

TEST(GuestFilterWordTest, AFilterIsGtestsVariable) {
  EXPECT_THAT(GuestFilterWord("Suite.Case", false),
              IsOkAndHolds("GTEST_FILTER=Suite.Case"));
}

TEST(GuestFilterWordTest, EveryCharacterOfAGtestPatternIsCarried) {
  EXPECT_THAT(GuestFilterWord("Inst/Suite_1.*:-Other?.Bad/0", false),
              IsOkAndHolds("GTEST_FILTER=Inst/Suite_1.*:-Other?.Bad/0"));
}

TEST(GuestFilterWordTest, ACharacterTheKernelLineCannotCarryIsRefused) {
  for (std::string bad : {"A.B C.D", "A.B\tC", "A\"B", "A'B", "A=B", "A\nB",
                          "A\\B", "A$B", "A;B"}) {
    EXPECT_THAT(GuestFilterWord(bad, false),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("--test_filter")))
        << bad;
  }
}

TEST(GuestFilterWordTest, AScriptGuestHasNothingToFilter) {
  EXPECT_THAT(
      GuestFilterWord("Suite.Case", true),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("script")));
}

}  // namespace
}  // namespace dcfs
