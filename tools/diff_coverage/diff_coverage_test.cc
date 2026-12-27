// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/diff_coverage/diff_coverage.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::EndsWith;
using ::testing::FieldsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::Optional;
using ::testing::Pair;
using ::testing::StartsWith;

// A line of dcfs/widget.cc in kReport.
constexpr int kUncoveredLine = 11;
constexpr std::string_view kOk = "none uncovered\n";

// The report of the tests: dcfs/widget.cc twice, as for two of its objects.
constexpr std::string_view kReport = R"(TN:
SF:dcfs/widget.cc
DA:10,3
DA:11,0
DA:12,2
DA:13,2,checksum
DA:20,0
BRDA:12,0,0,2
BRDA:12,0,1,0
BRDA:13,0,0,1
BRDA:13,0,1,1
BRDA:20,0,0,-
BRDA:20,0,1,-
BRDA:20,0,10,-
LH:4
LF:6
end_of_record
SF:dcfs/widget.cc
DA:10,1
DA:11,0
BRDA:12,0,0,0
end_of_record
SF:dcfs/widget.h
DA:5,0
end_of_record
SF:dcfs/widget_test.cc
DA:5,0
end_of_record
SF:dcfs/testonly/fake.cc
DA:5,0
end_of_record
SF:tools/unmeasured.cc
LF:0
end_of_record
SF:tools/parser_proof/proof_only/seen.cc
DA:5,0
end_of_record
SF:tools/helper.c
DA:7,0
DA:8,4
end_of_record
)";

// A table of exemptions with the rows.
std::string Table(std::string_view rows) {
  return absl::StrCat(
      "# Coverage\n\n## Gaps\n\n| File | Text | Reason |\n|---|---|---|\n"
      "| dcfs/widget.cc | elsewhere | never read |\n\n"
      "## Exempt changed lines\n\nProse.\n\n"
      "| File | Text of the line | Reason |\n|---|---|---|\n",
      rows, "\n## Known artifacts\n\n| File | not a row |\n");
}

// The report of the check for a change of the lines, with those rows.
std::string Judge(const ChangedLines &changed, std::string_view rows = "",
                  std::vector<std::string> prefixes = {"bedrock/", "dcfs/",
                                                       "tools/"},
                  std::string_view lcov = kReport) {
  absl::StatusOr<CoverageReport> report = ParseCoverageReport(lcov);
  absl::StatusOr<std::vector<Exemption>> exemptions =
      ParseExemptions(Table(rows));
  EXPECT_THAT(report, IsOk());
  EXPECT_THAT(exemptions, IsOk());
  if (!report.ok() || !exemptions.ok()) return "";
  DiffCoverageVerdict verdict =
      JudgeDiffCoverage(changed, *report, *exemptions, prefixes);
  EXPECT_EQ(verdict.passed, verdict.report.ends_with(kOk));
  return verdict.report;
}

TEST(ParseCoverageReportTest, AddsUpTheCountsOfAFile) {
  ASSERT_OK_AND_ASSIGN(CoverageReport report, ParseCoverageReport(kReport));
  EXPECT_THAT(report["dcfs/widget.cc"][10], FieldsAre(Optional(4), IsEmpty()));
  EXPECT_THAT(report["dcfs/widget.cc"][12],
              FieldsAre(Optional(2),
                        ElementsAre(Pair(Pair(0, 0), 2), Pair(Pair(0, 1), 0))));
  EXPECT_FALSE(report.contains("tools/unmeasured.cc"));
}

TEST(ParseCoverageReportTest, AFieldThatIsNoNumberIsAnError) {
  for (std::string_view line : {"DA:one,two", "DA:1", "BRDA:1,0,0,x"}) {
    EXPECT_THAT(ParseCoverageReport(absl::StrCat("SF:a.cc\n", line, "\n")),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr(absl::StrCat("'", line, "'"))));
  }
}

TEST(ParseChangedLinesTest, TheAddedLinesWithTheirNumbers) {
  EXPECT_THAT(
      ParseChangedLines("diff --git a/a.cc b/a.cc\n"
                        "index 1111111..2222222 100644\n"
                        "--- a/a.cc\n"
                        "+++ b/a.cc\n"
                        "@@ -10 +10 @@ int Run() {\n"
                        "-  int x = 1;\n"
                        "+  int x = 2;\n"
                        "@@ -12,2 +12,3 @@ int Run() {\n"
                        "--- a header, as it looks\n"
                        "-\n"
                        "+++ another\n"
                        "+\n"
                        "+  }\n"
                        "\\ No newline at end of file\n"
                        "--- a/b c.cc\t\n"
                        "+++ b/b c.cc\t\n"
                        "@@ -0,0 +1 @@\n"
                        "+int y;\n"
                        "--- a/gone.cc\n"
                        "+++ /dev/null\n"
                        "@@ -1 +0,0 @@\n"
                        "-int z;\n"),
      IsOkAndHolds(ElementsAre(
          Pair("a.cc", ElementsAre(FieldsAre(10, "  int x = 2;"),
                                   FieldsAre(12, "++ another"),
                                   FieldsAre(13, ""), FieldsAre(14, "  }"))),
          Pair("b c.cc", ElementsAre(FieldsAre(1, "int y;"))))));
  EXPECT_THAT(ParseChangedLines(""), IsOkAndHolds(IsEmpty()));
}

TEST(ParseChangedLinesTest, AQuotedNameIsAnErrorAndNotSkipped) {
  EXPECT_THAT(ParseChangedLines("+++ \"b/a\\tb.cc\"\n@@ -0,0 +1 @@\n+int x;\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("quoted file name")));
}

TEST(ParseExemptionsTest, TheRowsOfTheOneTable) {
  EXPECT_THAT(
      ParseExemptions(Table("| `a.cc` | `Unreachable()` | the kernel |\n"
                            "| b.cc | `x \\| y` | a pipe |  \n"
                            "| c.cc | `x` y | code |\n")),
      IsOkAndHolds(ElementsAre(FieldsAre("a.cc", "Unreachable()", "the kernel"),
                               FieldsAre("b.cc", "x | y", "a pipe"),
                               FieldsAre("c.cc", "`x` y", "code"))));
  EXPECT_THAT(ParseExemptions(Table("")), IsOkAndHolds(IsEmpty()));
  // The document can end in a row.
  EXPECT_THAT(ParseExemptions("## Exempt changed lines\n| a.cc | b | c |"),
              IsOkAndHolds(ElementsAre(FieldsAre("a.cc", "b", "c"))));
  EXPECT_THAT(ParseExemptions("# Coverage\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       "no \"## Exempt changed lines\" section"));
}

TEST(ParseExemptionsTest, ABadRowIsAnErrorWithItsLine) {
  for (std::string_view row :
       {"| a.cc | `Unreachable()` |  |", "| a.cc | text |",
        "| a.cc | text | reason", "| a.cc | text | reason \\|"}) {
    EXPECT_THAT(
        ParseExemptions(absl::StrCat("## Exempt changed lines\n", row, "\n")),
        StatusIs(absl::StatusCode::kInvalidArgument,
                 StartsWith("line 2: a row needs")))
        << row;
  }
}

TEST(ParseExemptionsTest, TheTableOfTheTreeIsRead) {
  ASSERT_OK_AND_ASSIGN(std::string document,
                       ScriptReadFile("docs/coverage.md"));
  EXPECT_THAT(ParseExemptions(document), IsOkAndHolds(Not(IsEmpty())));
}

TEST(JudgeDiffCoverageTest, CoveredAndUntouchedLinesPass) {
  // Line 14 is a comment. Line 11, which is uncovered, is not touched.
  EXPECT_EQ(Judge({{"dcfs/widget.cc",
                    {{.number = 10, .text = "a"},
                     {.number = 13, .text = "b"},
                     {.number = 14, .text = "// c"}}},
                   {"tools/helper.c", {{.number = 8, .text = "d"}}}}),
            "diff_coverage: ok: 4 changed lines checked, none uncovered\n");
}

TEST(JudgeDiffCoverageTest, EachUncoveredLineAndBranchIsNamed) {
  EXPECT_EQ(Judge({{"dcfs/widget.cc",
                    {{.number = 11, .text = "  return 1;"},
                     {.number = 12, .text = "  if (a) {"},
                     {.number = 20, .text = "b;"}}},
                   {"dcfs/widget.h", {{.number = 5, .text = "c;"}}},
                   {"tools/helper.c", {{.number = 7, .text = "d;"}}}}),
            "dcfs/widget.cc:11: line has no hit:   return 1;\n"
            "dcfs/widget.cc:12: branch 0.1 was never taken:   if (a) {\n"
            "dcfs/widget.cc:20: line has no hit: b;\n"
            "dcfs/widget.cc:20: branch 0.0 was never taken: b;\n"
            "dcfs/widget.cc:20: branch 0.1 was never taken: b;\n"
            "dcfs/widget.cc:20: branch 0.10 was never taken: b;\n"
            "dcfs/widget.h:5: line has no hit: c;\n"
            "tools/helper.c:7: line has no hit: d;\n"
            "diff_coverage: FAIL: 8 uncovered (lines 4, branches 4, files 0) "
            "among 5 changed lines; cover them, or list each in "
            "docs/coverage.md under \"Exempt changed lines\" with its "
            "reason\n");
}

TEST(JudgeDiffCoverageTest, ALineWithARowPassesWithItsReason) {
  ChangedLines changed = {
      {"dcfs/widget.cc",
       {{.number = kUncoveredLine, .text = "  Unreachable();"}}}};
  EXPECT_THAT(Judge(changed, "| dcfs/widget.cc | Unreachable() | why |\n"),
              AllOf(StartsWith("dcfs/widget.cc:11: listed in "
                               "docs/coverage.md: why\n"),
                    EndsWith(kOk)));
  for (std::string_view row : {"| dcfs/other.cc | Unreachable() | why |\n",
                               "| dcfs/widget.cc | Other() | why |\n"}) {
    EXPECT_THAT(Judge(changed, row), HasSubstr("files 0) among 1"));
  }
}

TEST(JudgeDiffCoverageTest, SomeFilesAreNotJudged) {
  for (std::string_view file :
       {"dcfs/widget_test.cc", "dcfs/testonly/fake.cc", "docs/notes.md",
        "tools/check.py", "bazel-out/dcfs/generated.cc",
        "tools/kernel_bugs/x/helper.c"}) {
    EXPECT_THAT(Judge({{std::string(file), {{.number = 5, .text = "x"}}}}),
                HasSubstr("ok: 0 changed lines"))
        << file;
  }
  EXPECT_THAT(Judge({{"dcfs/widget.cc", {{.number = 11, .text = "x"}}}}, "",
                    {"bench/"}),
              HasSubstr("ok: 0 changed lines"));
}

TEST(JudgeDiffCoverageTest, AnUnknownSourceIsAFindingAndAHeaderIsNot) {
  // Nothing that was measured links it, so none of its lines ran.
  for (std::string_view file :
       {"tools/check.cc", "tools/orphan.c", "dcfs/new.cc",
        "tools/unmeasured.cc", "tools/parser_proof/harness.cc"}) {
    EXPECT_THAT(Judge({{std::string(file), {{.number = 5, .text = "x"}}}}),
                AllOf(StartsWith(absl::StrCat(file, ": no coverage record: ")),
                      HasSubstr("files 1) among 0 changed lines")));
  }
  EXPECT_THAT(Judge({{"dcfs/new.h", {{.number = 5, .text = "x"}}}}),
              EndsWith(kOk));
  // An empty report passes nothing.
  EXPECT_THAT(Judge({{"dcfs/widget.cc", {{.number = 10, .text = "x"}}}}, "",
                    {"dcfs/"}, ""),
              HasSubstr("files 1)"));
}

TEST(JudgeDiffCoverageTest, AnUnknownSourceNeedsARowForItOrForEachLine) {
  ChangedLines changed = {{"tools/check.cc",
                           {{.number = 1, .text = "// new"},
                            {.number = 2, .text = "int Check()"}}}};
  EXPECT_THAT(
      Judge(changed, "| tools/check.cc | (no coverage record) | a main |\n"),
      StartsWith("tools/check.cc: listed in docs/coverage.md: a main\n"));
  constexpr std::string_view kFirst = "| tools/check.cc | // new | comment |\n";
  EXPECT_THAT(
      Judge(changed,
            absl::StrCat(kFirst, "| tools/check.cc | Check() | why |\n")),
      StartsWith("tools/check.cc: listed in docs/coverage.md: "
                 "comment; why\n"));
  // A reason that two rows share is said once.
  EXPECT_THAT(
      Judge(changed,
            absl::StrCat(kFirst, "| tools/check.cc | Check() | comment |\n")),
      StartsWith("tools/check.cc: listed in docs/coverage.md: comment\n"));
  EXPECT_THAT(Judge(changed, kFirst), HasSubstr("files 1)"));
}

TEST(JudgeDiffCoverageTest, WhatOnlyProofsRunNeedsNoRecord) {
  EXPECT_THAT(Judge({{"tools/parser_proof/proof_only/harness.cc",
                      {{.number = 1, .text = "x"}}}}),
              AllOf(HasSubstr("a source only proofs run"), EndsWith(kOk)));
  EXPECT_THAT(Judge({{"bedrock/proof/proof_only/stubs.cc",
                      {{.number = 1, .text = "x"}}}}),
              AllOf(HasSubstr("a source only proofs run"), EndsWith(kOk)));
  EXPECT_THAT(Judge({{"tools/sqlite_proof/proof_only/heap.cc",
                      {{.number = 1, .text = "x"}}}}),
              AllOf(HasSubstr("a source only proofs run"), EndsWith(kOk)));
  // With a record, it is judged by it.
  EXPECT_THAT(Judge({{"tools/parser_proof/proof_only/seen.cc",
                      {{.number = 5, .text = "x"}}}}),
              HasSubstr("seen.cc:5: line has no hit"));
}

}  // namespace
}  // namespace dcfs
