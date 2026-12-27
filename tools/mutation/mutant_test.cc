// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/mutant.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

// The mutant of the first `before` in `source`.
Mutant MutantOf(std::string_view source, std::string_view before,
                std::string_view replacement) {
  size_t start = source.find(before);
  return {.start = start,
          .end = start + before.size(),
          .replacement = std::string(replacement),
          .before = std::string(before)};
}

TEST(MutantTest, TheKeyHasNoLineAndNoLayout) {
  EXPECT_EQ(MutantKey({.file = "a.cc",
                       .function = "F",
                       .line = 7,
                       .op = "swap-args",
                       .replacement = "b,\n    a",
                       .before = "a,\tb"}),
            "a.cc | F | swap-args | a, b | b, a");
}

TEST(MutantTest, EachMutantIsWrittenAtItsPlace) {
  constexpr std::string_view kSource = "a < b + c;";
  std::vector<Mutant> mutants = {MutantOf(kSource, "c", ""),
                                 MutantOf(kSource, "a", "long")};
  EXPECT_THAT(WithMutants(kSource, mutants), IsOkAndHolds("long < b + ;"));
}

TEST(MutantTest, AMutantOfAnotherSourceIsAnError) {
  std::vector<Mutant> mutants = {MutantOf("a", "a", "b")};
  EXPECT_THAT(WithMutants("x", mutants),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  EXPECT_THAT(WithMutants("", mutants),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  // Two of one place.
  mutants.push_back(mutants[0]);
  EXPECT_THAT(WithMutants("a", mutants),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

TEST(MutantTest, OnlyAConstantConditionNeedsThePragma) {
  constexpr std::string_view kSource = "int a;\n";
  std::vector<Mutant> mutants = {MutantOf(kSource, "a", "b")};
  mutants[0].operator_name = "drop-branch";
  EXPECT_THAT(
      WithMutants(kSource, mutants),
      IsOkAndHolds("#pragma clang diagnostic ignored "
                   "\"-Wunreachable-code-aggressive\"\n#line 1\nint b;\n"));
  mutants[0].operator_name = "negate";
  EXPECT_THAT(WithMutants(kSource, mutants), IsOkAndHolds("int b;\n"));
}

}  // namespace
}  // namespace dcfs
