// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What bedrock's lint reads of this repository, or sends its reader to.
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/approved_macros.h"
#include "tools/style/rule_fixes.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::testing::IsEmpty;
using ::testing::Not;

// bedrock's //tools:style_matchers_test runs its .clang-tidy over tidy_bad.cc
// and tidy_good.cc, which hold it to its options.
TEST(LintConfigTest, IsBedrocksButForTheApprovedMacros) {
  ASSERT_OK_AND_ASSIGN(std::string ours,
                       ReadFileToString(RequiredVariable("CLANG_TIDY")));
  ASSERT_OK_AND_ASSIGN(
      std::string bedrocks,
      ReadFileToString(RequiredVariable("BEDROCK_CLANG_TIDY")));
  ASSERT_OK_AND_ASSIGN(std::string list,
                       ReadFileToString(RequiredVariable("MACROS")));
  ASSERT_OK_AND_ASSIGN(std::vector<ApprovedMacro> macros,
                       ParseApprovedMacros(list));
  EXPECT_EQ(WithMacroOptions(macros, bedrocks), ours)
      << "fix: make .clang-tidy bedrock's, then run `bazel run "
         "//tools:approved_macros -- --write`";
}

TEST(LintAdviceTest, NamesRulesThatAreWrittenHere) {
  std::vector<std::string_view> rules = MatcherRules();
  ASSERT_THAT(rules, Not(IsEmpty()));
  for (std::string_view rule : rules) {
    std::string fix = RuleFix(rule);
    EXPECT_THAT(ReadFileToString(fix.substr(fix.rfind(' ') + 1)),
                IsOkAndHolds(Not(IsEmpty())))
        << fix;
  }
}

}  // namespace
}  // namespace dcfs
