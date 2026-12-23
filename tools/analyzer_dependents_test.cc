// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of tools/analyzer_dependents.h: the query of a round, the rounds
// over a stand-in for Bazel, and the refusal text.
#include "tools/analyzer_dependents.h"

#include <cstddef>
#include <span>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr char kTagged[] = "attr(tags, 'llvm_static_analyzer', //...)";

TEST(UntaggedDependentsQuery, FirstRoundAsksForTheTaggedTargets) {
  EXPECT_EQ(UntaggedDependentsQuery({}),
            absl::StrCat("rdeps(//..., ", kTagged, ", 1) except ", kTagged,
                         " except kind('genquery|style_findings', //...)"
                         " except attr(tags, 'manual', "
                         "kind('test_suite', //...))"));
}

TEST(UntaggedDependentsQuery, LaterRoundsAddWhatWasFound) {
  std::vector<std::string> found = {"//x:a", "//x:b"};
  std::string set = absl::StrCat("(", kTagged, " + set(//x:a //x:b))");
  EXPECT_EQ(UntaggedDependentsQuery(found),
            absl::StrCat("rdeps(//..., ", set, ", 1) except ", set,
                         " except kind('genquery|style_findings', //...)"
                         " except attr(tags, 'manual', "
                         "kind('test_suite', //...))"));
}

// Only a manual suite is cut: an untagged target may reach the analyzer
// through a manual library, which `//...` then builds.
TEST(UntaggedDependentsQuery, AManualTargetThatIsNoSuiteIsNotCut) {
  std::string query = UntaggedDependentsQuery({});
  EXPECT_THAT(query, HasSubstr("attr(tags, 'manual', kind('test_suite', "));
  EXPECT_THAT(query, ::testing::Not(HasSubstr("'manual', //...")));
}

// Answers each round with the next of `rounds`, and records every query.
struct Rounds {
  std::vector<std::string> rounds = {};
  size_t fails_at = 0;  // the round (from 1) that fails, or none
  std::vector<std::string> asked = {};
  absl::StatusOr<std::string> operator()(std::span<const std::string> args) {
    asked.push_back(args[1]);
    EXPECT_EQ(args[0], "query");
    EXPECT_EQ(args[2], "--output=label_kind");
    if (asked.size() == fails_at) return absl::InternalError("bazel exit 7");
    if (asked.size() > rounds.size()) return std::string();
    return rounds[asked.size() - 1];
  }
};

TEST(FindUntaggedDependents, NothingFoundIsOneRoundAndNoName) {
  Rounds rounds = {.rounds = {""}};
  absl::StatusOr<std::vector<std::string>> named =
      FindUntaggedDependents(rounds);
  ASSERT_TRUE(named.ok());
  EXPECT_THAT(*named, IsEmpty());
  EXPECT_EQ(rounds.asked.size(), 1u);
}

// A chain costs a round for each layer; a generated file is followed (its
// reader is the next round's) and not named.
TEST(FindUntaggedDependents,
     AChainIsNamedWholeAndAGeneratedFileIsOnlyFollowed) {
  Rounds rounds = {.rounds = {
                       "cc_library rule //x:lib\n"
                       "generated file //x:lib.txt\n",
                       "cc_test rule //x:lib_test\n",
                   }};
  absl::StatusOr<std::vector<std::string>> named =
      FindUntaggedDependents(rounds);
  ASSERT_TRUE(named.ok());
  EXPECT_THAT(*named, ElementsAre("//x:lib", "//x:lib_test"));
  ASSERT_EQ(rounds.asked.size(), 3u);
  EXPECT_THAT(rounds.asked[1], HasSubstr("set(//x:lib //x:lib.txt)"));
  EXPECT_THAT(rounds.asked[2],
              HasSubstr("set(//x:lib //x:lib.txt //x:lib_test)"));
}

TEST(FindUntaggedDependents, AGeneratedFileAloneNamesNothing) {
  Rounds rounds = {.rounds = {"generated file //x:lib.txt\n"}};
  absl::StatusOr<std::vector<std::string>> named =
      FindUntaggedDependents(rounds);
  ASSERT_TRUE(named.ok());
  EXPECT_THAT(*named, IsEmpty());
  EXPECT_EQ(rounds.asked.size(), 2u);
}

TEST(FindUntaggedDependents, AFailedQueryIsItsStatusNotAnEmptyAnswer) {
  Rounds rounds = {.rounds = {"cc_library rule //x:lib\n"}, .fails_at = 2};
  EXPECT_THAT(FindUntaggedDependents(rounds),
              StatusIs(absl::StatusCode::kInternal, "bazel exit 7"));
  Rounds first = {.fails_at = 1};
  EXPECT_THAT(FindUntaggedDependents(first),
              StatusIs(absl::StatusCode::kInternal, "bazel exit 7"));
}

TEST(UntaggedDependentsText, NamesTheTargetsAndTheFix) {
  std::vector<std::string> named = {"//x:a", "//x:b"};
  EXPECT_EQ(UntaggedDependentsProblem(named),
            "untagged targets depend on a llvm_static_analyzer target "
            "(//third_party/llvm:static_analyzer): //x:a //x:b");
  EXPECT_THAT(UntaggedDependentsFix(),
              HasSubstr("tag them llvm_static_analyzer"));
}

}  // namespace
}  // namespace dcfs
