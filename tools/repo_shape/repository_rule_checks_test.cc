// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/repository_rule_checks.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "groundrules/refusal_testonly.h"
#include "gtest/gtest.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr std::string_view kMarked =
    "def _i(rctx):\n    return rctx.repo_metadata(reproducible = True)\n";
constexpr std::string_view kRule = "r = repository_rule(implementation = _i)\n";

std::vector<std::string> Rules(std::string_view text) {
  return TextsOfRealRules(RepositoryRulesReproducible(
      SourceTree({{"x/r.bzl", std::string(text)},
                  {"x/BUILD.bazel", "repository_rule()\n"}})));
}

TEST(RepositoryRulesReproducible, TakesAnImplementationThatSaysSo) {
  EXPECT_THAT(Rules(absl::StrCat(kMarked, kRule)), IsEmpty());
}

TEST(RepositoryRulesReproducible, TakesAReasonAboveTheRule) {
  for (std::string_view reason :
       {"# not reproducible: reads $HOME\n",
        "# not reproducible: reads $HOME\n# and more.\n"}) {
    EXPECT_THAT(Rules(absl::StrCat(reason, kRule)), IsEmpty()) << reason;
  }
}

TEST(RepositoryRulesReproducible, RefusesWhatIsNoReasonAboveTheRule) {
  for (std::string_view above : {"# not reproducible:\n", "# A rule.\n",
                                 "# not reproducible: reads $HOME\n\n",
                                 "# not reproducible: reads $HOME\nx = 1\n"}) {
    EXPECT_THAT(Rules(absl::StrCat(above, kRule)),
                ElementsAre(HasSubstr("defines a repository rule")))
        << above;
  }
}

TEST(RepositoryRulesReproducible, RefusesAnotherImplementation) {
  constexpr std::string_view kGood =
      "return rctx.repo_metadata(reproducible = True)";
  for (std::string_view body :
       {"pass", "return", "return rctx", "return rctx.execute()",
        "return rctx.repo_metadata()",
        "return rctx.repo_metadata(reproducible = False)",
        "return repo_metadata(reproducible = True)",
        "return other.repo_metadata(reproducible = True)",
        "'return rctx.repo_metadata(reproducible = True)'"}) {
    EXPECT_THAT(Rules(absl::StrCat("def _i(rctx):\n    ", body, "\n", kRule)),
                ElementsAre(AllOf(HasSubstr("defines a repository rule"),
                                  HasSubstr("fix: return rctx."))))
        << body;
  }
  EXPECT_THAT(Rules(absl::StrCat("def _i(rctx):\n    if rctx.attr.x:\n        ",
                                 kGood, "\n    pass\n", kRule)),
              ElementsAre(HasSubstr("defines a repository rule")));
  EXPECT_THAT(Rules(absl::StrCat("def _i(rctx):\n    if rctx.attr.x:\n"
                                 "        return None\n    ",
                                 kGood, "\n", kRule)),
              ElementsAre(HasSubstr("defines a repository rule")));
  EXPECT_THAT(Rules(absl::StrCat("def _j(rctx):\n    ", kGood, "\n", kRule)),
              ElementsAre(HasSubstr("defines a repository rule")));
  EXPECT_THAT(Rules(kRule),
              ElementsAre(HasSubstr("defines a repository rule")));
  // A def in another is not the one that the rule names.
  EXPECT_THAT(Rules(absl::StrCat("def _j():\n    def _i(rctx):\n        ",
                                 kGood, "\n    pass\n", kRule)),
              ElementsAre(HasSubstr("defines a repository rule")));
  EXPECT_THAT(Rules("r = repository_rule(_i)\n"),
              ElementsAre(HasSubstr("x/r.bzl:1: defines")));
}

TEST(RepositoryRulesReproducible, PassesOverAnotherFunction) {
  EXPECT_THAT(Rules("my_repository_rule(implementation = _i)\n"), IsEmpty());
}

TEST(RepositoryRulesReproducible, JudgesEachRuleOfAFile) {
  EXPECT_THAT(Rules(absl::StrCat(kMarked, "def _j(rctx):\n    pass\n", kRule,
                                 "b = repository_rule(implementation = _j)\n")),
              ElementsAre(HasSubstr("x/r.bzl:6: defines")));
  EXPECT_THAT(Rules(absl::StrCat("# not reproducible: reads $HOME\n", kRule,
                                 "b = repository_rule(implementation = _j)\n")),
              ElementsAre(HasSubstr("x/r.bzl:3: defines")));
}

TEST(RepositoryRulesReproducible, RefusesAFileThatDoesNotParse) {
  EXPECT_THAT(Rules("r = repository_rule(\n"),
              ElementsAre(HasSubstr("x/r.bzl: does not parse, so its "
                                    "repository rules cannot be read")));
  EXPECT_THAT(Rules("r = rule(\n"), IsEmpty());
}

}  // namespace
}  // namespace dcfs
