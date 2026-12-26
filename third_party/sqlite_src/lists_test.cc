// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// lists.bzl ($LISTS_BZL) is what the pinned main.mk ($MAIN_MK) says. Bazel
// cannot read main.mk, so its lists are copied (third_party/sqlite_src/
// README.md, "Regenerating the lists"): a new pin that adds a source or a flag
// fails here and names it, rather than build a fixture that lacks it.
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::testing::Contains;
using ::testing::Gt;
using ::testing::SizeIs;

class ListsTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(makefile_,
                         ScriptReadFile(ScriptPathFromEnv("MAIN_MK")));
    absl::StrReplaceAll({{"\\\n", " "}}, &makefile_);
    ASSERT_OK_AND_ASSIGN(lists_,
                         ScriptReadFile(ScriptPathFromEnv("LISTS_BZL")));
  }

  // The words the make variable `name` gets from its `=` and `+=` lines, those
  // that name a file relative to the tree.
  std::vector<std::string> MakeWords(std::string_view name) const {
    RE2 assignment(absl::StrCat("(?m)^", name, R"([ \t]*\+?=[ \t]*(.*)$)"));
    std::vector<std::string> words;
    std::string_view rest = makefile_;
    std::string value;
    while (RE2::FindAndConsume(&rest, assignment, &value)) {
      absl::StrReplaceAll({{"$(TOP)/", ""}}, &value);
      for (std::string_view word :
           absl::StrSplit(value, absl::ByAnyChar(" \t"), absl::SkipEmpty())) {
        words.emplace_back(word);
      }
    }
    return words;
  }

  // The strings of the list `name`, one a line.
  std::vector<std::string> BzlList(std::string_view name) const {
    std::string body;
    EXPECT_TRUE(RE2::PartialMatch(
        lists_, absl::StrCat("(?ms)^", name, R"( = \[\n(.*?)^\])"), &body))
        << name;
    std::vector<std::string> strings;
    std::string_view rest = body;
    std::string string;
    static const absl::NoDestructor<RE2> kString(R"re((?m)^\s*"(.*)",$)re");
    while (RE2::FindAndConsume(&rest, *kString, &string)) {
      strings.push_back(string);
    }
    return strings;
  }

  std::string makefile_;
  std::string lists_;
};

// Fewer words than each of these is a main.mk that was not understood.
constexpr size_t kFewestTestSources = 50;
constexpr size_t kFewestSources = 100;
constexpr size_t kFewestFlags = 10;

TEST_F(ListsTest, TheTestSources) {
  std::vector<std::string> wanted = MakeWords("TESTSRC");
  ASSERT_THAT(wanted, SizeIs(Gt(kFewestTestSources)));
  EXPECT_EQ(BzlList("TESTSRC"), wanted);
}

TEST_F(ListsTest, TheSourcesAreTheGeneratedAndTheListedOnes) {
  std::vector<std::string> wanted = MakeWords("SRC");
  ASSERT_THAT(wanted, SizeIs(Gt(kFewestSources)));
  std::vector<std::string> generated = BzlList("GENERATED_SRC");
  for (const std::string &name : generated) {
    EXPECT_THAT(wanted, Contains(name));
  }
  std::erase_if(wanted, [&](const std::string &name) {
    return absl::c_linear_search(generated, name);
  });
  EXPECT_EQ(BzlList("SQLITE_SRC"), wanted);
}

TEST_F(ListsTest, TheFixturesFlags) {
  std::vector<std::string> wanted = MakeWords("TESTFIXTURE_FLAGS");
  ASSERT_THAT(wanted, SizeIs(Gt(kFewestFlags)));
  for (std::string &flag : wanted) absl::StrReplaceAll({{R"("")", ""}}, &flag);
  EXPECT_EQ(BzlList("TESTFIXTURE_FLAGS"), wanted);
}

}  // namespace
}  // namespace dcfs
