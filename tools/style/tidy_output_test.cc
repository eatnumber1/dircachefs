// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/style/tidy_output.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/style/canned_diagnostics.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Matcher;
using ::testing::SizeIs;
using ::testing::StartsWith;

Matcher<StyleFinding> Finding(std::string_view file, int line,
                              std::string_view rule) {
  return AllOf(Field(&StyleFinding::file, Eq(file)),
               Field(&StyleFinding::line, Eq(line)),
               Field(&StyleFinding::rule, Eq(rule)));
}

TEST(ParseTidyOutputTest, SplitsPerCheckAndDropsTheErrorMarker) {
  TidyOutput output = ParseTidyOutput(
      "dcfs/a.cc:12:3: error: do not use 'else' after 'return' "
      "[readability-else-after-return,-warnings-as-errors]\n"
      "   12 |   } else {\n"
      "      |     ^~~~~~\n"
      "./dcfs/a.h:5:1: error: two checks [misc-a,misc-b,-warnings-as-errors]\n"
      "external/abseil-cpp+/absl/x.h:1:1: error: not ours [misc-a]\n");
  EXPECT_THAT(output.failures, IsEmpty());
  EXPECT_THAT(
      output.findings,
      ElementsAre(Finding("dcfs/a.cc", 12, "readability-else-after-return"),
                  Finding("dcfs/a.h", 5, "misc-a"),
                  Finding("dcfs/a.h", 5, "misc-b"),
                  Finding("external/abseil-cpp+/absl/x.h", 1, "misc-a")));
}

TEST(ParseTidyOutputTest, AFileThatDoesNotParseIsAFailure) {
  EXPECT_THAT(
      ParseTidyOutput("Error while processing dcfs/a.cc.\n"
                      "dcfs/a.cc:1:10: fatal error: 'x.h' file not found\n")
          .failures,
      SizeIs(2));
}

// Dropped as not ours, it made a remote run report nothing.
TEST(ParseTidyOutputTest, APathOutsideTheWorkspaceIsAFailure) {
  for (std::string_view line :
       {"/unknown-root/dcfs/a.cc:12:3: error: x [misc-a]\n",
        "/unknown-root/dcfs/a.cc:14:5: error: banned_std "
        "[custom-banned-std,-warnings-as-errors]\n"}) {
    TidyOutput output = ParseTidyOutput(line);
    EXPECT_THAT(output.findings, IsEmpty());
    EXPECT_THAT(output.failures, SizeIs(1));
  }
}

TEST(ParseTidyOutputTest, AQueryThatClangTidyRejectsIsAFailure) {
  for (std::string_view line :
       {"error: 1:1: Matcher not found: fooBar in 'banned-std' "
        "[clang-tidy-config,-warnings-as-errors]\n",
        "error: unsupported query kind 'SetOutputKind' in 'x' "
        "[clang-tidy-config,-warnings-as-errors]\n"}) {
    TidyOutput output = ParseTidyOutput(line);
    EXPECT_THAT(output.findings, IsEmpty());
    EXPECT_THAT(output.failures, SizeIs(1));
  }
}

TEST(ParseTidyOutputTest, ACustomDiagnosticIsAFindingOfItsRule) {
  TidyOutput output =
      ParseTidyOutput(Diagnostic("dcfs/a.cc:14:5", "banned-std", "banned_std",
                                 "std::function<void()> f;"));
  EXPECT_THAT(output.failures, IsEmpty());
  EXPECT_THAT(output.findings, ElementsAre(StyleFinding{.file = "dcfs/a.cc",
                                                        .line = 14,
                                                        .column = 5,
                                                        .rule = "banned_std",
                                                        .message = ""}));
}

TEST(ParseTidyOutputTest, ReadsTheSourceLineOfACallAndTheTableOfAWalk) {
  TidyOutput output = ParseTidyOutput(absl::StrCat(
      Diagnostic("bedrock/backing_syscalls.cc:20:3", "door-twin-call",
                 "door_twin_call", "  syscalls::read(fd, buf, 16);"),
      Diagnostic("dcfs/a.cc:12:30", "unordered-walk", "unordered_walk",
                 "  for (const auto &[id, f] : files_) {")));
  EXPECT_THAT(output.findings,
              ElementsAre(Field(&StyleFinding::message,
                                "   syscalls::read(fd, buf, 16);"),
                          Field(&StyleFinding::message, "files_")));
}

TEST(ParseTidyOutputTest, AWalkWhoseCaretIsCutOffHasNoTable) {
  TidyOutput output = ParseTidyOutput(
      "dcfs/a.cc:12:3: error: unordered_walk [custom-unordered-walk]\n"
      "   12 |   for (int x : files_) {");
  EXPECT_THAT(output.findings, ElementsAre(Field(&StyleFinding::message, "?")));
}

TEST(ParseTidyOutputTest, ADiagnosticThatIsTheLastLineHasNoSource) {
  EXPECT_THAT(ParseTidyOutput("dcfs/a.cc:12:3: error: x [misc-a]").findings,
              ElementsAre(Finding("dcfs/a.cc", 12, "misc-a")));
}

// clang-tidy prints the source line under the first diagnostic of a location
// only.
TEST(ParseTidyOutputTest, ALaterDiagnosticReadsTheLinesOfTheFirst) {
  constexpr std::string_view kSource =
      "inline const char *BenchDeepPath() { return 1; }";
  TidyOutput output = ParseTidyOutput(
      absl::StrCat(Diagnostic("bench/tree.h:22:1", "char-pointer-string",
                              "char_pointer_string", kSource),
                   "bench/tree.h:22:1: error: function_with_body "
                   "[custom-function,-warnings-as-errors]\n"
                   "bench/tree.h:22:1: error: door_twin_call "
                   "[custom-door-twin-call,-warnings-as-errors]\n"));
  EXPECT_THAT(output.failures, IsEmpty());
  EXPECT_THAT(
      output.findings,
      ElementsAre(Field(&StyleFinding::message, ""),
                  Field(&StyleFinding::message,
                        absl::StrCat("function_with_body: ", kSource)),
                  Field(&StyleFinding::message, absl::StrCat(" ", kSource))));
}

TEST(WorkspacePathTest, DropsTheExecRoot) {
  EXPECT_THAT(WorkspacePath("/buildbuddy-execroot/dcfs/a.cc"), Eq("dcfs/a.cc"));
  EXPECT_THAT(WorkspacePath("/x/execroot/_main/dcfs/a.cc"), Eq("dcfs/a.cc"));
  EXPECT_THAT(WorkspacePath("./dcfs/a.cc"), Eq("dcfs/a.cc"));
}

// The walked table when the caret stands under `expression` of `line`.
std::string TableAt(std::string_view line, std::string_view expression) {
  return WalkedTable(
      line, absl::StrCat(std::string(line.find(expression), ' '), "^~~~"));
}

TEST(WalkedTableTest, IsTheNameUnderTheCaret) {
  EXPECT_THAT(TableAt("  for (auto &x : files_) {", "files_"), Eq("files_"));
  EXPECT_THAT(TableAt("  for (auto &x : *ctx.fills.inflight) {", "*ctx"),
              Eq("ctx.fills.inflight"));
  EXPECT_THAT(TableAt("  for (x : a->b_) {", "a->b_"), Eq("a->b_"));
  EXPECT_THAT(TableAt("  for (x : Table()) {", "Table"), Eq("Table()"));
  EXPECT_THAT(TableAt("  it = table.begin();", "table"), Eq("table"));
  EXPECT_THAT(TableAt("  for (x : {1, 2}) {", "{1"), Eq("?"));
  EXPECT_THAT(WalkedTable("  x", ""), Eq("?"));
  EXPECT_THAT(WalkedTable("  x", "      ^"), Eq("?"));
}

TEST(HeaderFailuresTest, NamesTheFirstErrorOfOurs) {
  EXPECT_THAT(
      HeaderFailures("dcfs/h.h:8:1: error: unknown type name 'size_t'\n"
                     "dcfs/h.h:9:3: error: use of undeclared identifier 'x'\n"
                     "status: 1\n",
                     "dcfs/h.h"),
      ElementsAre(StartsWith(
          "dcfs/h.h:8: unknown type name 'size_t': this header does not "
          "compile alone; fix: include what the header uses")));
  EXPECT_THAT(HeaderFailures(
                  "dcfs/h.h:2:10: fatal error: 'dcfs/gone.h' file not found\n"
                  "status: 1\n",
                  "dcfs/h.h"),
              ElementsAre(HasSubstr("'dcfs/gone.h' file not found")));
}

TEST(HeaderFailuresTest, AHeaderThatCompilesHasNone) {
  EXPECT_THAT(HeaderFailures("status: 0\n", "dcfs/h.h"), IsEmpty());
}

TEST(HeaderFailuresTest, AnyOtherFailureNamesTheHeader) {
  EXPECT_THAT(
      HeaderFailures("", "dcfs/h.h"),
      ElementsAre(AllOf(HasSubstr("dcfs/h.h"), HasSubstr("no status"))));
  EXPECT_THAT(
      HeaderFailures("clang: error: unknown argument: '-fnope'\nstatus: 1\n",
                     "dcfs/h.h"),
      ElementsAre(AllOf(HasSubstr("dcfs/h.h"),
                        HasSubstr("unknown argument: '-fnope'"))));
  EXPECT_THAT(
      HeaderFailures("external/abseil/x.h:1:1: error: unknown type name 'y'\n"
                     "status: 1\n",
                     "dcfs/h.h"),
      ElementsAre(
          AllOf(HasSubstr("dcfs/h.h"), HasSubstr("unknown type name 'y'"))));
  EXPECT_THAT(
      HeaderFailures("status: 139\n", "dcfs/h.h"),
      ElementsAre(AllOf(HasSubstr("dcfs/h.h"), HasSubstr("status 139"))));
}

TEST(ParsedHeaderTest, IsBelowTheTarget) {
  EXPECT_THAT(ParsedHeader("bazel-out/k8/bin/dcfs/_style/a/dcfs/h.h.parse.txt"),
              Eq("dcfs/h.h"));
}

TEST(ReportedMacroTest, IsReadFromTheMessage) {
  StyleFinding finding{
      .file = "dcfs/a.h",
      .line = 1,
      .column = 1,
      .rule = std::string(kMacroUsageRule),
      .message =
          "function-like macro 'RET_CHECK_EQ' used; consider a "
          "'constexpr' template function"};
  EXPECT_THAT(ReportedMacro(finding), Eq("RET_CHECK_EQ"));
  finding.rule = "misc-a";
  EXPECT_THAT(ReportedMacro(finding), Eq(""));
}

TEST(AnalysedFilesTest, AreThoseWithAnOutputAndTheirTargets) {
  EXPECT_THAT(
      AnalysedFiles(std::vector<std::string>{
          "bazel-out/k8-fastbuild/bin/dcfs/_style/a/dcfs/a.cc.tidy.txt",
          "bazel-out/k8-fastbuild/bin/dcfs/_style/a/dcfs/a.cc.flags.txt",
          "bazel-out/k8-fastbuild/bin/dcfs/_style/a.cc.tidy.txt",
          "dcfs/a.cc.tidy.txt"}),
      ElementsAre("*a", "dcfs/a.cc"));
}

}  // namespace
}  // namespace dcfs
