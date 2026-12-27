// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The modules of dcfs.tla, $CHAIN, are a chain: dcfs is its last, each but the
// first extends the one before it and nothing else, and each is in it. Nothing
// follows the ==== that ends a module, since SANY does not read it. The rest of
// what a module has to be SANY checks.
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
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

// The text of modules, by their names.
using Modules = absl::btree_map<std::string, std::string>;

// What the text extends: a line for each EXTENDS.
std::string Extended(std::string_view text) {
  static const absl::NoDestructor<RE2> kExtends(R"((?m)^\s*EXTENDS\s+(.*)$)");
  std::vector<std::string> extended;
  std::string line;
  while (RE2::FindAndConsume(&text, *kExtends, &line)) {
    extended.push_back(line);
  }
  return absl::StrJoin(extended, "; ");
}

std::vector<std::string> ChainProblems(Modules modules) {
  static const absl::NoDestructor<RE2> kEnd(R"(\n={4,}\s*$)");
  constexpr std::string_view kFirstExtends =
      "Naturals, FiniteSets, Sequences, TLC";
  std::vector<std::string> problems;
  std::string name = "dcfs";
  // From the last to the first; a module is taken out when it is reached, so
  // that a circle ends too.
  while (true) {
    auto module = modules.find(name);
    if (module == modules.end()) {
      problems.push_back(absl::StrCat("the chain has no module ", name));
      break;
    }
    if (!RE2::PartialMatch(module->second, *kEnd)) {
      problems.push_back(absl::StrCat(name, " does not end with ===="));
    }
    std::string before = Extended(module->second);
    modules.erase(module);
    if (before == kFirstExtends) break;
    name = std::move(before);
  }
  for (const auto &[left, text] : modules) {
    problems.push_back(absl::StrCat("dcfs does not extend ", left));
  }
  return problems;
}

constexpr std::string_view kFirst =
    "---- MODULE a ----\nEXTENDS Naturals, FiniteSets, Sequences, TLC\n====\n";

TEST(ModuleChainTest, EachModuleExtendsTheOneBeforeIt) {
  std::string first(kFirst);
  EXPECT_THAT(ChainProblems({{"a", first}, {"dcfs", "EXTENDS a\n===="}}),
              IsEmpty());
  // b is beside the chain.
  EXPECT_THAT(ChainProblems({{"a", first},
                             {"b", "EXTENDS a\n====\n"},
                             {"dcfs", "EXTENDS a\n====\n"}}),
              ElementsAre("dcfs does not extend b"));
  EXPECT_THAT(
      ChainProblems({{"a", first}, {"dcfs", "EXTENDS a\nEXTENDS TLC\n====\n"}}),
      ElementsAre("the chain has no module a; TLC", "dcfs does not extend a"));
  EXPECT_THAT(ChainProblems({{"dcfs", "EXTENDS a, TLC\n====\n"}}),
              ElementsAre("the chain has no module a, TLC"));
  EXPECT_THAT(
      ChainProblems({{"a", first}}),
      ElementsAre("the chain has no module dcfs", "dcfs does not extend a"));
}

TEST(ModuleChainTest, NothingFollowsTheEndOfAModule) {
  EXPECT_THAT(
      ChainProblems(
          {{"a", absl::StrCat(kFirst, "A == 1\n")}, {"dcfs", "EXTENDS a\n"}}),
      ElementsAre("dcfs does not end with ====", "a does not end with ===="));
}

TEST(ModuleChainTest, TheModulesOfDcfsAreAChain) {
  Modules modules;
  std::string chain = ScriptEnv("CHAIN");
  for (std::string_view path : absl::StrSplit(chain, ' ')) {
    ASSERT_OK_AND_ASSIGN(std::string text, ScriptReadFile(path));
    std::string_view name = path.substr(path.rfind('/') + 1);
    modules.emplace(absl::StripSuffix(name, ".tla"), std::move(text));
  }
  EXPECT_THAT(ChainProblems(modules), IsEmpty());
}

}  // namespace
}  // namespace dcfs
