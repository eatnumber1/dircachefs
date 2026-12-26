// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The modules of dcfs.tla are a chain: each of $CHAIN, but the first, extends
// the one before it and nothing else, and the last is dcfs. SANY checks the
// rest of what a module has to be.
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

// The name of a module and its text.
using Module = std::pair<std::string, std::string>;

std::vector<std::string> ChainProblems(const std::vector<Module> &modules) {
  static const absl::NoDestructor<RE2> kExtends(R"((?m)^\s*EXTENDS\s+(.*)$)");
  std::vector<std::string> problems;
  std::string before = "Naturals, FiniteSets, Sequences, TLC";
  for (const auto &[name, text] : modules) {
    std::vector<std::string> extended;
    std::string_view rest = text;
    std::string line;
    while (RE2::FindAndConsume(&rest, *kExtends, &line)) {
      extended.push_back(line);
    }
    std::string all = absl::StrJoin(extended, "; ");
    if (all != before) {
      problems.push_back(absl::StrCat(name, " extends [", all, "], want [",
                                      before, "]"));
    }
    before = name;
  }
  if (before != "dcfs") {
    problems.push_back(
        absl::StrCat("the last module is ", before, ", want dcfs"));
  }
  return problems;
}

TEST(ModuleChainTest, EachModuleExtendsTheOneBeforeIt) {
  const std::string first =
      "---- MODULE a ----\nEXTENDS Naturals, FiniteSets, Sequences, TLC\n";
  EXPECT_THAT(ChainProblems({{"a", first}, {"dcfs", "EXTENDS a\n===="}}),
              IsEmpty());
  EXPECT_THAT(ChainProblems({{"a", first},
                             {"b", "EXTENDS a\nEXTENDS TLC\n"},
                             {"c", "EXTENDS a\n"},
                             {"d", ""}}),
              ElementsAre("b extends [a; TLC], want [a]",
                          "c extends [a], want [b]", "d extends [], want [c]",
                          "the last module is d, want dcfs"));
}

TEST(ModuleChainTest, TheModulesOfDcfsAreAChain) {
  std::vector<Module> modules;
  std::string chain = ScriptEnv("CHAIN");
  for (std::string_view path : absl::StrSplit(chain, ' ')) {
    ASSERT_OK_AND_ASSIGN(std::string text, ScriptReadFile(path));
    std::string_view name = path.substr(path.rfind('/') + 1);
    modules.emplace_back(absl::StripSuffix(name, ".tla"), std::move(text));
  }
  EXPECT_THAT(ChainProblems(modules), IsEmpty());
}

}  // namespace
}  // namespace dcfs
