// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/style/verdict.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/style/canned_diagnostics.h"
#include "tools/style/tidy_output.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::Each;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::StartsWith;
using ::testing::UnorderedElementsAre;

constexpr std::string_view kOpen =
    "absl::Status Backing::Open(const Path &p) {";
constexpr std::string_view kElse =
    "dcfs/a.cc:12:3: error: do not use 'else' after 'return' "
    "[readability-else-after-return,-warnings-as-errors]\n";
constexpr std::string_view kElseRow =
    "dcfs/a.cc|Backing::Open|readability-else-after-return|1\n";

constexpr int kOpenLine = 10;

// The sources of one file, whose lines from kOpenLine to 20 are Backing::Open.
Sources OneSource() {
  return {{"dcfs/a.cc",
           SourceFrom(kOpenLine, {kOpen, "  int a;", "  int b;", "  int c;",
                                  "  int d;", "  int e;", "  int f;",
                                  "  int g;", "  int h;", "  int i;", "}"})}};
}

// The finding of the matcher `rule` (spelled as its check) at `place`.
std::string InOpen(std::string_view place, std::string_view check,
                   std::string_view text) {
  return Diagnostic(place, check, check, text);
}

const std::string &ThinCall() {
  static const absl::NoDestructor<std::string> kCall(
      InOpen("dcfs/a.cc:14:5", "thin-syscall-twin",
             "    syscalls::read(fd, buf, 16);"));
  return *kCall;
}
constexpr std::string_view kThinRow =
    "dcfs/a.cc|Backing::Open|thin_syscall_twin|1\n";

const std::string &Walk() {
  static const absl::NoDestructor<std::string> kWalk(InOpen(
      "dcfs/a.cc:14:20", "unordered-walk", "    for (auto &x : files_) {"));
  return *kWalk;
}
constexpr std::string_view kWalkRow =
    "# a sum, order does not matter\n"
    "dcfs/a.cc|Backing::Open(files_)|unordered_walk|1\n";

class VerdictTest : public ::testing::Test {
 protected:
  VerdictTest() {
    lists_.tidy_config = "Checks: '-*,misc-a'\nHeaderFilterRegex: x\n";
  }

  // What the lint found when clang-tidy printed `text`, after the function
  // listing of Backing::Open.
  absl::StatusOr<LintFindings> Found(std::string_view text) {
    ASSIGN_OR_RETURN(std::string directory,
                     MakeTempDirectory(::testing::TempDir(), "style"));
    std::string path = absl::StrCat(directory, "/a.cc.tidy.txt");
    RETURN_IF_ERROR(WriteStringToFile(
        path, absl::StrCat(text, Definition("dcfs/a.cc:10", kOpen))));
    std::vector<std::string> outputs = {path};
    return ReadLintFindings(outputs, lists_.macros, sources_);
  }

  std::vector<std::string> TreeProblems(std::string_view text) {
    absl::StatusOr<LintFindings> found = Found(text);
    if (!found.ok()) {
      return {found.status().ToString()};
    }
    absl::StatusOr<StyleVerdict> verdict = JudgeTree(*found, lists_, sources_);
    if (!verdict.ok()) {
      return {verdict.status().ToString()};
    }
    return verdict->problems;
  }

  std::vector<std::string> ProblemsIn(
      std::string_view text,
      const absl::btree_set<std::string> &scope = {"dcfs/a.cc"}) {
    absl::StatusOr<LintFindings> found = Found(text);
    if (!found.ok()) {
      return {found.status().ToString()};
    }
    absl::StatusOr<std::vector<std::string>> problems =
        JudgeFiles(*found, lists_, sources_, scope);
    if (!problems.ok()) {
      return {problems.status().ToString()};
    }
    return *problems;
  }

  StyleLists lists_;
  Sources sources_ = OneSource();
};

TEST_F(VerdictTest, AListedFindingPasses) {
  lists_.allowlist = kElseRow;
  EXPECT_THAT(ProblemsIn(kElse), IsEmpty());
  EXPECT_THAT(TreeProblems(kElse), IsEmpty());
}

TEST_F(VerdictTest, AnUnlistedOneIsRefused) {
  auto new_finding = StartsWith(
      "new: dcfs/a.cc|Backing::Open|readability-else-after-return|1 (0 "
      "known)");
  EXPECT_THAT(ProblemsIn(kElse), ElementsAre(new_finding));
  EXPECT_THAT(TreeProblems(kElse), ElementsAre(new_finding));
}

TEST_F(VerdictTest, AListedOneThatIsGoneIsStale) {
  lists_.allowlist = kElseRow;
  EXPECT_THAT(ProblemsIn(""), ElementsAre(StartsWith("stale: dcfs/a.cc|")));
  EXPECT_THAT(TreeProblems(""), ElementsAre(StartsWith("stale: dcfs/a.cc|")));
}

TEST_F(VerdictTest, WhatIsOutsideTheScopeIsNotJudged) {
  lists_.allowlist = "dcfs/gone.cc|Elsewhere|misc-a|1\n";
  sources_["dcfs/other.cc"] = "int y;  // NOLINT\n";
  EXPECT_THAT(ProblemsIn("dcfs/other.cc:3:1: error: another file [misc-a]\n"),
              IsEmpty());
}

// Its findings may come from the translation units of other targets.
TEST_F(VerdictTest, AHeaderInTheScopeIsNeverStale) {
  lists_.allowlist = "dcfs/a.h|Inline|misc-b|1\n";
  EXPECT_THAT(ProblemsIn("", {"dcfs/a.h"}), IsEmpty());
  EXPECT_THAT(TreeProblems(""), ElementsAre(StartsWith("stale: dcfs/a.h|")));
}

TEST_F(VerdictTest, AThinCallIsHeldToItsOwnList) {
  auto refused = AllOf(StartsWith("new: dcfs/a.cc|Backing::Open|"
                                  "thin_syscall_twin|1 "),
                       HasSubstr("tools/thin_syscall_twin_sites.txt"),
                       Not(HasSubstr("tools/style_checks_allow.txt")));
  EXPECT_THAT(ProblemsIn(ThinCall()), ElementsAre(refused));
  EXPECT_THAT(TreeProblems(ThinCall()), ElementsAre(refused));
  lists_.thin_allowlist = kThinRow;
  EXPECT_THAT(ProblemsIn(ThinCall()), IsEmpty());
  EXPECT_THAT(TreeProblems(ThinCall()), IsEmpty());
  EXPECT_THAT(TreeProblems(""),
              ElementsAre(AllOf(StartsWith("stale: "),
                                HasSubstr("thin_syscall_twin_sites.txt"))));
}

TEST_F(VerdictTest, AThinCallInTheStyleListIsStillRefused) {
  lists_.allowlist = kThinRow;
  EXPECT_THAT(TreeProblems(ThinCall()), Contains(StartsWith("new: ")));
}

TEST_F(VerdictTest, AWalkIsHeldToItsOwnList) {
  auto refused =
      AllOf(StartsWith("new: dcfs/a.cc|Backing::Open(files_)|unordered_walk|1 "
                       "(0 known) -- walk a sorted copy"),
            HasSubstr("reason in the comment directly above to "
                      "tools/unordered_walk_sites.txt"));
  EXPECT_THAT(ProblemsIn(Walk()), ElementsAre(refused));
  EXPECT_THAT(TreeProblems(Walk()), ElementsAre(refused));
  lists_.walk_allowlist = kWalkRow;
  EXPECT_THAT(ProblemsIn(Walk()), IsEmpty());
  EXPECT_THAT(TreeProblems(Walk()), IsEmpty());
  EXPECT_THAT(TreeProblems(""),
              ElementsAre(AllOf(StartsWith("stale: "),
                                HasSubstr("unordered_walk_sites.txt"))));
}

TEST_F(VerdictTest, AWalksLineHasAReasonOfItsOwn) {
  lists_.walk_allowlist =
      absl::StrCat("# The header of the list, then its marker:\n",
                   "# shrink-only: bar-count\n",
                   "dcfs/a.cc|Backing::Open(files_)|unordered_walk|1\n");
  EXPECT_THAT(TreeProblems(Walk()),
              ElementsAre(AllOf(HasSubstr("unordered_walk_sites.txt:3:"),
                                HasSubstr("has no reason above it"))));
  lists_.walk_allowlist =
      absl::StrCat(kWalkRow, "dcfs/a.cc|Close(files_)|unordered_walk|1\n");
  EXPECT_THAT(TreeProblems(Walk()),
              Contains(HasSubstr("unordered_walk_sites.txt:3:")));
}

TEST_F(VerdictTest, ACallOfTheBackingLayerIsReportedAndNeverFails) {
  std::string call = InOpen("dcfs/a.cc:14:5", "door-twin-call", "    Foo();");
  EXPECT_THAT(ProblemsIn(call), IsEmpty());
  ASSERT_OK_AND_ASSIGN(LintFindings found, Found(call));
  ASSERT_OK_AND_ASSIGN(StyleVerdict verdict,
                       JudgeTree(found, lists_, sources_));
  EXPECT_THAT(verdict.problems, IsEmpty());
  EXPECT_THAT(
      verdict.report,
      ElementsAre("     1 door_twin_call (report only)",
                  "report-only: dcfs/a.cc|Backing::Open|door_twin_call|1"));
}

TEST_F(VerdictTest, AFileThatDoesNotCompileIsRefused) {
  for (std::string_view line :
       {"dcfs/a.cc:1:10: fatal error: 'x.h' file not found\n",
        "dcfs/a.cc:9:1: error: 'x.h' file not found "
        "[clang-diagnostic-error]\n"}) {
    EXPECT_THAT(ProblemsIn(line), ElementsAre(HasSubstr("dcfs/a.cc:")));
    EXPECT_THAT(TreeProblems(line), ElementsAre(HasSubstr("dcfs/a.cc:")));
  }
}

TEST_F(VerdictTest, ASuppressionWithNoReasonIsRefused) {
  sources_["dcfs/a.cc"] = "int x0;  // NOLINT\n";
  EXPECT_THAT(ProblemsIn("", {"dcfs/a.cc"}),
              ElementsAre(StartsWith("dcfs/a.cc:1: NOLINT")));
  EXPECT_THAT(TreeProblems(""), ElementsAre(StartsWith("dcfs/a.cc:1: NOLINT")));
}

TEST_F(VerdictTest, ADenialWithNoReasonIsRefused) {
  lists_.tidy_config = "Checks: '-*,-misc-a'\nOther: 1\n";
  EXPECT_THAT(ProblemsIn(""), ElementsAre(HasSubstr("denies misc-a")));
  EXPECT_THAT(TreeProblems(""), ElementsAre(HasSubstr("denies misc-a")));
}

constexpr std::string_view kMacros =
    "./dcfs/a.h:3:9: warning: function-like macro 'RET_CHECK_EQ' used; "
    "consider a 'constexpr' template function "
    "[cppcoreguidelines-macro-usage]\n"
    "./dcfs/a.h:4:9: warning: variadic macro 'LOG_ALL' used; consider using a "
    "'constexpr' variadic template function "
    "[cppcoreguidelines-macro-usage]\n"
    "./dcfs/a.h:5:9: warning: macro 'kLimit' used to declare a constant; "
    "consider using a 'constexpr' constant [cppcoreguidelines-macro-usage]\n";

TEST_F(VerdictTest, AnAllowanceDropsTheFindingsOfItsMacro) {
  lists_.macros =
      "RET_CHECK_EQ|exempt|2026-10-19|r|russ\n"
      "STALE|exempt|2026-10-19|r|russ\n"
      "NONE|exempt|2026-10-19||russ\n";
  EXPECT_THAT(TreeProblems(kMacros),
              ElementsAre(StartsWith("new: dcfs/a.h|<file scope>|"
                                     "cppcoreguidelines-macro-usage|2 "),
                          HasSubstr("the allowance of STALE is stale")));
  EXPECT_THAT(ProblemsIn(kMacros, {"dcfs/a.h"}),
              ElementsAre(StartsWith("new: dcfs/a.h|<file scope>|"
                                     "cppcoreguidelines-macro-usage|2 ")));
}

TEST_F(VerdictTest, AssertIsAFindingInProductionCodeAlone) {
  constexpr std::string_view kText =
      "#include <cassert>\n"
      "#include <assert.h>\n"
      "void F(int x) {\n"
      "  assert(x > 0);\n"
      "  static_assert(sizeof(int) == 4);\n"
      "  // assert(x);\n"
      "  const char *s = \"assert(x)\";\n"
      "  my::assert (x);\n"
      "}\n";
  sources_ = {{"bench/c.cc", std::string(kText)},
              {"other/c.cc", std::string(kText)},
              {"dcfs/a_test.cc", std::string(kText)},
              {"dcfs/testonly/b.cc", std::string(kText)}};
  ASSERT_OK_AND_ASSIGN(LintFindings found, Found(""));
  EXPECT_THAT(found.findings, ElementsAre(Field(&StyleFinding::line, 1),
                                          Field(&StyleFinding::line, 2),
                                          Field(&StyleFinding::line, 4)));
  EXPECT_THAT(found.findings,
              Each(AllOf(Field(&StyleFinding::file, "bench/c.cc"),
                         Field(&StyleFinding::rule, "check_in_production"))));
}

TEST_F(VerdictTest, OutputsAreReadOnceEachAndOnlyForOurFiles) {
  ASSERT_OK_AND_ASSIGN(
      LintFindings found,
      Found("dcfs/a.h:5:1: error: x [misc-a,-warnings-as-errors]\n"
            "dcfs/a.h:5:1: error: x [misc-a,-warnings-as-errors]\n"
            "external/abseil-cpp+/absl/x.h:1:1: error: not ours [misc-a]\n"));
  EXPECT_THAT(found.findings,
              ElementsAre(Field(&StyleFinding::file, "dcfs/a.h")));
  EXPECT_THAT(found.functions, Not(IsEmpty()));
  EXPECT_THAT(found.failures, IsEmpty());
}

TEST_F(VerdictTest, AFunctionsComplexityIsHeldToTheStyleList) {
  constexpr std::string_view kComplex =
      "dcfs/a.cc:10:1: error: function 'Open' has cognitive complexity of 21 "
      "(threshold 15) [readability-function-cognitive-complexity]\n";
  EXPECT_THAT(TreeProblems(kComplex), ElementsAre(StartsWith("new: ")));
  lists_.allowlist =
      "dcfs/a.cc|Backing::Open|readability-function-cognitive-complexity|21\n";
  ASSERT_OK_AND_ASSIGN(LintFindings found, Found(kComplex));
  ASSERT_OK_AND_ASSIGN(StyleVerdict verdict,
                       JudgeTree(found, lists_, sources_));
  EXPECT_THAT(verdict.problems, IsEmpty());
  EXPECT_THAT(verdict.report,
              ElementsAre("     1 readability-function-cognitive-complexity"));
}

TEST_F(VerdictTest, AListThatDoesNotParseIsAnError) {
  ASSERT_OK_AND_ASSIGN(LintFindings found, Found(""));
  StyleLists bad = lists_;
  bad.allowlist = "one line\n";
  EXPECT_THAT(JudgeTree(found, bad, sources_),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(JudgeFiles(found, bad, sources_, {"dcfs/a.cc"}),
              StatusIs(absl::StatusCode::kInvalidArgument));
  lists_.macros = "one line\n";
  EXPECT_THAT(JudgeTree(found, lists_, sources_),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(Found(""), StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST_F(VerdictTest, AnOutputThatIsNotThereIsAnError) {
  std::vector<std::string> outputs = {"no/such.tidy.txt"};
  EXPECT_THAT(ReadLintFindings(outputs, "", sources_),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(VerdictTest, AParseThatFailedIsAFailure) {
  ASSERT_OK_AND_ASSIGN(std::string directory,
                       MakeTempDirectory(::testing::TempDir(), "style"));
  std::vector<std::string> outputs = {
      absl::StrCat(directory, "/h.h.parse.txt")};
  ASSERT_THAT(WriteStringToFile(outputs[0],
                                "dcfs/h.h:8:1: error: unknown type name 'x'\n"
                                "status: 1\n"),
              IsOk());
  ASSERT_OK_AND_ASSIGN(LintFindings found,
                       ReadLintFindings(outputs, "", sources_));
  EXPECT_THAT(found.failures, ElementsAre(StartsWith("dcfs/h.h:8: ")));
}

TEST(UnanalysedProblemsTest, ATargetWithNoOutputIsNamed) {
  std::vector<std::string> outputs = {
      "bazel-out/k8-fastbuild/bin/dcfs/_style/a/dcfs/a.cc.tidy.txt"};
  constexpr std::string_view kCovered =
      "//dcfs:a dcfs/a.cc\n//dcfs:a_variant dcfs/a.cc\n//dcfs:a *\n";
  EXPECT_THAT(UnanalysedProblems(kCovered, outputs), IsEmpty());
  EXPECT_THAT(
      UnanalysedProblems(
          absl::StrCat(kCovered,
                       "//dcfs:ubsan_test dcfs/ubsan_test.cc\n//dcfs:gen *\n"),
          outputs),
      UnorderedElementsAre(
          StartsWith("//dcfs:ubsan_test is not analysed by the style checks "
                     "(no clang-tidy output for dcfs/ubsan_test.cc)"),
          StartsWith("//dcfs:gen is not analysed")));
}

}  // namespace
}  // namespace dcfs
