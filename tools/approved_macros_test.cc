// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// tools/approved_macros.txt and .clang-tidy agree, and each disagreement is
// reported. That the C++ sources agree is for //tools:style_checks_test.
#include "tools/approved_macros.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::Pair;
using ::testing::StartsWith;

constexpr std::string_view kAllowed =
    "cppcoreguidelines-macro-usage.AllowedRegexp";
constexpr std::string_view kIgnored =
    "readability-identifier-naming.MacroDefinitionIgnoredRegexp";

auto Named(std::string_view name) {
  return Field("name", &ApprovedMacro::name, Eq(name));
}

// The tree's list and configuration.
class ApprovedMacrosTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(std::string list,
                         ReadFileToString(RequiredVariable("MACROS")));
    ASSERT_OK_AND_ASSIGN(macros_, ParseApprovedMacros(list));
    ASSERT_OK_AND_ASSIGN(config_,
                         ReadFileToString(RequiredVariable("CLANG_TIDY")));
  }

  // The line of `name` in the list, or null.
  const ApprovedMacro *absl_nullable Find(std::string_view name) const {
    for (const ApprovedMacro &macro : macros_) {
      if (macro.name == name) return &macro;
    }
    return nullptr;
  }

  std::vector<ApprovedMacro> macros_;
  std::string config_;
};

TEST_F(ApprovedMacrosTest, TheConfigurationIsMadeFromTheList) {
  EXPECT_THAT(ConfigProblems(macros_, config_), IsEmpty());
  // Without it, clang-tidy does not read AllowedRegexp.
  EXPECT_THAT(config_, HasSubstr("cppcoreguidelines-macro-usage.CheckCapsOnly: "
                                 "false"));
}

TEST_F(ApprovedMacrosTest, ADriftedConfigurationIsReportedAndWrittenAnew) {
  std::string drifted = absl::StrReplaceAll(config_, {{"(F|", "("}});
  EXPECT_THAT(ConfigProblems(macros_, drifted),
              ElementsAre(AllOf(StartsWith(absl::StrCat(
                                    ".clang-tidy: ", kIgnored, " is not '^(")),
                                HasSubstr("fix: run `bazel run "
                                          "//tools:approved_macros"))));
  EXPECT_EQ(WithMacroOptions(macros_, drifted), config_);
}

TEST_F(ApprovedMacrosTest, TheListNamesWhatItIsMeantTo) {
  for (const ApprovedMacro &macro : macros_) {
    EXPECT_FALSE(macro.name.ends_with("_H_"))
        << macro.name << ": a header guard needs no line";
  }
  // The private helper of a macro has our prefix.
  ASSERT_NE(Find("DCFS_BACKSTOP"), nullptr);
  EXPECT_EQ(Find("DCFS_BACKSTOP")->kind, MacroKind::kPrefixed);
  // What a function can express is no macro.
  EXPECT_THAT(macros_, Not(Contains(Named("DCFS_INJECT"))));
  EXPECT_THAT(macros_, Not(Contains(Named("EXPECT_HELPER"))));
}

TEST_F(ApprovedMacrosTest, OneRunOfClangTidyChecksAFile) {
  // A second run, without the allowances, once found the stale ones.
  ASSERT_OK_AND_ASSIGN(std::string rules,
                       ReadFileToString(RequiredVariable("STYLE_CHECKS_BZL")));
  for (std::string_view gone :
       {"StyleMacros", ".macros.txt", "_MACRO_USAGE_CONFIG"}) {
    EXPECT_THAT(rules, Not(HasSubstr(gone)));
  }
}

TEST(MacroOptionsTest, OnlyPrefixedNamesNeedThePrefixAndNoneIsAllowed) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<ApprovedMacro> macros,
      ParseApprovedMacros("KEPT|exempt|2026-10-19|returns|russ\n"
                          "DCFS_GRANTED|prefixed|2026-10-19||russ\n"
                          "FROM_A_LIBRARY|third_party|2026-10-19||libfuse\n"));
  EXPECT_THAT(
      MacroOptions(macros),
      ElementsAre(
          Pair(kAllowed, "'^$'"),
          Pair(kIgnored, "'^(FROM_A_LIBRARY|KEPT|[A-Z][A-Z0-9_]*_H_)$'")));
  EXPECT_THAT(MacroOptions({}),
              ElementsAre(Pair(kAllowed, "'^$'"),
                          Pair(kIgnored, "'^([A-Z][A-Z0-9_]*_H_)$'")));
}

TEST(ParseApprovedMacrosTest, AMalformedLineIsAnError) {
  for (std::string_view line :
       {"DCFS_A|other|2026-10-19||words", "x y|exempt|2026-10-19||words",
        "NAME|exempt|today||words", "NAME|exempt|2026-10-19||",
        "NAME|third_party|2026-10-19|| ", "NAME|exempt|2026-10-19|words",
        "NAME|exempt"}) {
    EXPECT_THAT(ParseApprovedMacros(line),
                StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr(line)));
  }
  EXPECT_THAT(ParseApprovedMacros("NAME|prefixed|2026-10-19||words"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("does not start with DCFS_")));
  EXPECT_THAT(
      ParseApprovedMacros("A|exempt|2026-10-19||w\nA|exempt|2026-10-19||w"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("listed twice")));
}

TEST(ApprovedMacrosToolTest, WritesTheConfigurationOfTheWorkspace) {
  ASSERT_OK_AND_ASSIGN(std::string root, ScriptNewDirectory("workspace"));
  std::string config = absl::StrCat(root, "/.clang-tidy");
  std::string_view old = "Checks: '-*'\n  $1: 'drifted'\n  $2: 'drifted'\n";
  std::string drifted =
      absl::StrReplaceAll(old, {{"$1", kAllowed}, {"$2", kIgnored}});
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(root, "/tools/approved_macros.txt"),
                              "NAME|exempt|2026-10-19||russ\n"),
              IsOk());
  ASSERT_THAT(ScriptWriteFile(config, drifted), IsOk());
  std::vector<std::pair<std::string, std::string>> environment = {
      {"BUILD_WORKSPACE_DIRECTORY", root}};
  auto run = [&](const std::vector<std::string> &args) {
    return RunScript(ScriptPathFromEnv("TOOL"), args,
                     {.environment = environment});
  };
  for (const std::vector<std::string> &wrong :
       {std::vector<std::string>{}, {"--read"}}) {
    ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome, run(wrong));
    EXPECT_EQ(outcome.exit_code, 1);
    EXPECT_THAT(outcome.output, HasSubstr("usage: tools/bazel run"));
  }
  EXPECT_THAT(ReadFileToString(config), IsOkAndHolds(drifted));

  ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome, run({"--write"}));
  EXPECT_EQ(outcome.exit_code, 0) << outcome.output;
  EXPECT_THAT(ReadFileToString(config),
              IsOkAndHolds(absl::StrCat("Checks: '-*'\n  ", kAllowed,
                                        ": '^$'\n  ", kIgnored,
                                        ": '^(NAME|[A-Z][A-Z0-9_]*_H_)$'\n")));
}

TEST(ApprovedMacrosToolTest, AWorkspaceItCannotReadIsRefused) {
  ASSERT_OK_AND_ASSIGN(std::string root, ScriptNewDirectory("unreadable"));
  std::string list = absl::StrCat(root, "/tools/approved_macros.txt");
  auto refuses = [&](std::string_view workspace, std::string_view message) {
    std::vector<std::pair<std::string, std::string>> environment = {
        {"BUILD_WORKSPACE_DIRECTORY", std::string(workspace)}};
    ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome,
                         RunScript(ScriptPathFromEnv("TOOL"), {"--write"},
                                   {.environment = environment}));
    EXPECT_EQ(outcome.exit_code, 1);
    EXPECT_THAT(outcome.output, HasSubstr(message));
  };
  refuses("", "usage: tools/bazel run");
  refuses(root, "approved_macros.txt");
  ASSERT_THAT(ScriptWriteFile(list, "NAME|exempt\n"), IsOk());
  refuses(root, "NAME|exempt");
  ASSERT_THAT(ScriptWriteFile(list, "NAME|exempt|2026-10-19||russ\n"), IsOk());
  refuses(root, ".clang-tidy");
}

}  // namespace
}  // namespace dcfs
