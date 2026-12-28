// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/test_tier_checks.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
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
using ::testing::Matcher;

// What the check says of `files`, where the list of the known has `known`.
std::vector<std::string> Tiers(SourceTree::Files files,
                               std::string_view known = "") {
  files["tools/repo_shape_test_tiers.txt"] = absl::StrCat("# known\n", known);
  return TextsOfRealRules(ExplicitTestTier(SourceTree(files)));
}

Matcher<std::vector<std::string>> HasOneIn(std::string_view path) {
  return ElementsAre(HasSubstr(absl::StrCat(
      path,
      ": has 1 test target(s) with no explicit size and timeout, 0 known")));
}

TEST(ExplicitTestTier, WantsASizeAndATimeout) {
  for (std::string_view call : {R"(sh_test(name = "a", size = "small"))",
                                R"(native.sh_test(name = "a", size = "small"))",
                                R"(cc_test(name = "a", timeout = "short"))",
                                R"(tlc_test(name = "a"))"}) {
    EXPECT_THAT(Tiers({{"tools/BUILD.bazel", std::string(call)}}),
                HasOneIn("tools/BUILD.bazel"))
        << call;
  }
  EXPECT_THAT(
      Tiers({{"tools/BUILD.bazel",
              "sh_test(name = 'a', size = 'small', timeout = 'short')\n"
              "cc_library(name = 'b')\n"},
             {"test/BUILD",
              "sh_test(name = 'c', size = 'large', timeout = 'long')\n"}}),
      IsEmpty());
}

TEST(ExplicitTestTier, PassesOverACallThatPassesKeywordsOn) {
  EXPECT_THAT(Tiers({{"tools/BUILD.bazel", "sh_test(name = 'a', **kwargs)"}}),
              IsEmpty());
}

TEST(ExplicitTestTier, WantsTheSizeAloneOfATestInAGuest) {
  for (std::string_view macro :
       {"kernel_facts_test", "qemu_cc_test", "qemu_test", "tla_trace_test",
        "wrapped_qemu_cc_test"}) {
    EXPECT_THAT(Tiers({{"dcfs/BUILD.bazel",
                        absl::StrCat(macro, "(name = 'a', size = 'small')")}}),
                IsEmpty())
        << macro;
    for (std::string_view arguments :
         {"name = 'a'", "name = 'a', size = 'small', timeout = 'eternal'"}) {
      EXPECT_THAT(Tiers({{"dcfs/BUILD.bazel",
                          absl::StrCat(macro, "(", arguments, ")")}}),
                  HasOneIn("dcfs/BUILD.bazel"))
          << macro << "(" << arguments << ")";
    }
  }
}

TEST(ExplicitTestTier, WantsBothOfANamedTestInABzlFile) {
  for (std::string_view call :
       {"native.sh_test(name = name)",
        "native.sh_test(name = name, timeout = 'short')",
        "helper_test(name = name, size = 'small')",
        // What a variable holds is a test if it is given a size.
        "test_rule(name = name, size = 'small')"}) {
    EXPECT_THAT(Tiers({{"test/qemu/m.bzl",
                        absl::StrCat("def suite(name):\n    ", call, "\n")}}),
                HasOneIn("test/qemu/m.bzl"))
        << call;
  }
  // A call without a name declares no target.
  EXPECT_THAT(
      Tiers({{"test/qemu/m.bzl",
              "def suite(name):\n"
              "    helper_test(size = None)\n"
              "    native.filegroup(name = name)\n"
              "    native.sh_test(\n"
              "        name = name, size = 'small', timeout = 'short')\n"}}),
      IsEmpty());
}

// What the check says of a macro m_test, whose definition is `macro`, and of a
// call of it that gives no tier.
std::vector<std::string> TiersOfMacro(std::string_view macro) {
  return Tiers({{"test/qemu/m.bzl", std::string(macro)},
                {"test/qemu/BUILD.bazel", "m_test(name = 'a')\n"}});
}

TEST(ExplicitTestTier, ReadsTheTestInAMacroThatTakesNoSize) {
  constexpr std::string_view kMacro =
      "def m_test(name):\n    _m_test(name = name, size = 'small'%s)\n";
  EXPECT_THAT(TiersOfMacro(absl::StrFormat(kMacro, ", timeout = 'short'")),
              IsEmpty());
  EXPECT_THAT(TiersOfMacro(absl::StrFormat(kMacro, "")),
              HasOneIn("test/qemu/m.bzl"));
}

TEST(ExplicitTestTier, ReadsTheCallOfAMacroThatTakesASize) {
  for (std::string_view macro :
       {"def m_test(name, size = None):\n"
        "    _m_test(name = name, size = size, timeout = 'short')\n",
        "def m_test(name, **kwargs):\n"
        "    _m_test(name = name, size = size, timeout = 'short')\n",
        "def m_test(name, **kwargs):\n"
        "    _m_test(name = name, size = 'small', timeout = timeout)\n",
        "def m_test(name, **kwargs):\n"
        "    qemu_test(name = name, size = 'small', timeout = t, **kwargs)\n",
        // One definition of two takes a size.
        "def m_test(name):\n    pass\n"
        "def m_test(name, size):\n    pass\n"}) {
    EXPECT_THAT(TiersOfMacro(macro), HasOneIn("test/qemu/BUILD.bazel"))
        << macro;
  }
}

TEST(ExplicitTestTier, PassesOverTheCallOfAMacroThatSetsTheTier) {
  for (std::string_view macro :
       {"def m_test(name, **kwargs):\n"
        "    qemu_test(name = name, size = 'enormous', **kwargs)\n",
        "def m_test(name, **kwargs):\n"
        "    x(name = name, size = 'small', timeout = 'short', **kwargs)\n"}) {
    EXPECT_THAT(TiersOfMacro(macro), IsEmpty()) << macro;
  }
}

TEST(ExplicitTestTier, PassesOverTheMacrosThatBedrockDefines) {
  for (std::string_view macro : {"exec_properties_test", "guest_margin_test",
                                 "memory_test", "verdict_test"}) {
    EXPECT_THAT(Tiers({{"tools/BUILD.bazel",
                        absl::StrCat(macro, "(name = 'a', of = ':b')\n")}}),
                IsEmpty())
        << macro;
  }
}

TEST(ExplicitTestTier, HoldsTheListToTheNumberOfTests) {
  constexpr std::string_view kOne = "sh_test(name = 'a', size = 'small')\n";
  std::string two = absl::StrCat(kOne, kOne);
  EXPECT_THAT(Tiers({{"tools/BUILD.bazel", two}}, "tools/BUILD.bazel 2\n"),
              IsEmpty());
  EXPECT_THAT(Tiers({{"tools/BUILD.bazel", two}}, "tools/BUILD.bazel 1\n"),
              ElementsAre(HasSubstr("has 2 test target(s) with no explicit "
                                    "size and timeout, 1 known")));
  EXPECT_THAT(
      Tiers({{"tools/BUILD.bazel", std::string(kOne)}},
            "tools/BUILD.bazel 2\n"),
      ElementsAre(HasSubstr("lists 2 for tools/BUILD.bazel, which has 1")));
}

TEST(ExplicitTestTier, PassesOverCarriedCopiesAndOtherFiles) {
  EXPECT_THAT(Tiers({{"tools/carried_copies.txt",
                      "third_party/p/BUILD.bazel | unmodified | x | y | z\n"},
                     {"third_party/p/BUILD.bazel", "sh_test(name = 'a')\n"},
                     {"docs/a.md", "sh_test(name = 'a')\n"}}),
              IsEmpty());
}

TEST(ExplicitTestTier, RefusesAFileThatDoesNotParse) {
  EXPECT_THAT(Tiers({{"tools/BUILD.bazel", "sh_test(name = \n"}}),
              ElementsAre(AllOf(
                  HasSubstr("tools/BUILD.bazel: does not parse, so its "
                            "tests cannot be read: INVALID_ARGUMENT: line 2: "),
                  HasSubstr("fix: make it valid Starlark"))));
}

}  // namespace
}  // namespace dcfs
