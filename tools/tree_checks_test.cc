// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The completeness check of tools/tree_checks.h over fixture lists.
#include "tools/tree_checks.h"

#include <string>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

TEST(CheckTreeChecksList, ACompleteSuiteIsClean) {
  EXPECT_THAT(CheckTreeChecksList({"//tools:a_test", "//tools:b_test"},
                                  {"//tools:b_test", "//tools:a_test"}),
              IsEmpty());
}

TEST(CheckTreeChecksList, ATreeWideTestMissingFromTheSuiteIsNamed) {
  std::vector<std::string> problems = CheckTreeChecksList(
      {"//tools:a_test", "//dcfs:new_users_test"}, {"//tools:a_test"});
  ASSERT_THAT(problems, testing::SizeIs(1));
  EXPECT_THAT(problems[0], HasSubstr("//dcfs:new_users_test"));
  EXPECT_THAT(problems[0], HasSubstr("not in TREE_CHECKS"));
}

TEST(CheckTreeChecksList, ASuiteEntryThatDoesNotMatchIsNamed) {
  std::vector<std::string> problems = CheckTreeChecksList(
      {"//tools:a_test"}, {"//tools:a_test", "//tools:unit_test"});
  ASSERT_THAT(problems, testing::SizeIs(1));
  EXPECT_THAT(problems[0], HasSubstr("//tools:unit_test"));
  EXPECT_THAT(problems[0], HasSubstr("does not meet the criterion"));
}

TEST(CheckTreeChecksList, AnEntryNamedTwiceIsNamed) {
  EXPECT_THAT(CheckTreeChecksList({"//tools:a_test"},
                                  {"//tools:a_test", "//tools:a_test"}),
              ElementsAre(HasSubstr("//tools:a_test twice")));
}

TEST(CheckTreeChecksList, AnEmptyTreeAndSuiteAreClean) {
  EXPECT_THAT(CheckTreeChecksList({}, {}), IsEmpty());
}

}  // namespace
}  // namespace dcfs
