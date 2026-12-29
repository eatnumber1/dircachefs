// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs $CHECK, the diff-coverage check, on ranges of a repository made here.
// No proof, and none tried: the check is a program that runs git, and crux-llvm
// starts no process.
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"
#include "weakens/command_runner.h"
#include "weakens/process_runner.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::EndsWith;
using ::testing::FieldsAre;
using ::testing::HasSubstr;
using ::testing::StartsWith;

constexpr std::string_view kExemptions =
    "## Exempt changed lines\n\n| File | Text | Reason |\n|---|---|---|\n";
constexpr std::string_view kCovered = "SF:tools/a.cc\nDA:1,1\nDA:2,1\n";
constexpr std::string_view kUncovered = "SF:tools/a.cc\nDA:1,1\nDA:2,0\n";

class CheckTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(work_, ScriptNewDirectory("work"));
    repo_ = absl::StrCat(work_, "/repo");
    Put("repo/docs/coverage.md", kExemptions);
    Put("repo/tools/a.cc", "int a;\n");
    Put("covered.dat", kCovered);
    Put("uncovered.dat", kUncovered);
    Git({"init", "-q"});
    Commit();
    Put("repo/tools/a.cc", "int a;\nint b;\n");
    Commit();
  }

  void Put(std::string_view path, std::string_view text) const {
    ASSERT_THAT(ScriptWriteFile(absl::StrCat(work_, "/", path), text), IsOk());
  }

  std::string Git(std::initializer_list<std::string_view> arguments) {
    std::vector<std::string> argv = {"git", "-C", repo_};
    argv.insert(argv.end(), arguments.begin(), arguments.end());
    absl::StatusOr<CommandResult> result = runner_.Run(argv);
    EXPECT_THAT(result, IsOkAndHolds(FieldsAre(0, testing::_)));
    return result.ok() ? result->output : "";
  }

  void Commit() {
    Git({"add", "-A"});
    Git({"commit", "-q", "-m", "work"});
  }

  // Runs the check as `bazel run` does, in the work directory.
  ScriptOutcome Check(const std::vector<std::string> &arguments) const {
    std::vector<std::pair<std::string, std::string>> environment = {
        {"BUILD_WORKSPACE_DIRECTORY", repo_},
        {"BUILD_WORKING_DIRECTORY", work_}};
    absl::StatusOr<ScriptOutcome> run = RunScript(
        ScriptPathFromEnv("CHECK"), arguments, {.environment = environment});
    EXPECT_THAT(run, IsOk());
    return run.ok() ? *std::move(run) : ScriptOutcome{.exit_code = -1};
  }

  std::string work_;
  std::string repo_;
  ProcessRunner runner_ = ProcessRunner(ScriptEnv("PATH"));
};

TEST_F(CheckTest, GitDoesNoWorkInTheBackground) {
  EXPECT_EQ(Git({"config", "--get", "maintenance.auto"}), "false\n");
  EXPECT_EQ(Git({"config", "--get", "gc.auto"}), "0\n");
}

TEST_F(CheckTest, JudgesTheRangeByTheReport) {
  EXPECT_THAT(Check({"--base=HEAD^", "--lcov=../covered.dat"}),
              FieldsAre(0,
                        "diff_coverage: ok: 1 changed lines checked, none "
                        "uncovered\n"));
  EXPECT_THAT(Check({"--base=HEAD^", "--lcov=../uncovered.dat"}),
              FieldsAre(1, StartsWith("tools/a.cc:2: line has no hit: int b;\n"
                                      "diff_coverage: FAIL: 1 uncovered ")));
  // An empty range, by each end.
  EXPECT_THAT(Check({"--base=HEAD", "--lcov=../uncovered.dat"}),
              FieldsAre(0, HasSubstr("ok: 0 changed lines")));
  EXPECT_THAT(
      Check({"--base=HEAD^", "--head=HEAD^", "--lcov=../uncovered.dat"}),
      FieldsAre(0, HasSubstr("ok: 0 changed lines")));
}

TEST_F(CheckTest, ReadsTheExemptions) {
  Put("rows.md", absl::StrCat(kExemptions, "| tools/a.cc | int b; | why |\n"));
  EXPECT_THAT(Check({"--base=HEAD^", "--lcov=../uncovered.dat",
                     absl::StrCat("--exemptions=", work_, "/rows.md")}),
              FieldsAre(0, HasSubstr("tools/a.cc:2: listed in ")));
  Put("bad.md", "# Nothing\n");
  EXPECT_THAT(
      Check({"--base=HEAD^", "--lcov=../covered.dat",
             absl::StrCat("--exemptions=", work_, "/bad.md")}),
      FieldsAre(2, AllOf(HasSubstr("/bad.md"),
                         HasSubstr("no \"## Exempt changed lines\" section"))));
  EXPECT_THAT(Check({"--base=HEAD^", "--lcov=../covered.dat",
                     absl::StrCat("--exemptions=", work_, "/none.md")}),
              FieldsAre(2, HasSubstr("none.md")));
}

TEST_F(CheckTest, TheTableOfTheTreeIsRead) {
  ASSERT_OK_AND_ASSIGN(std::string table,
                       ScriptReadFile(ScriptPathFromEnv("EXEMPTIONS")));
  Put("repo/docs/coverage.md", table);
  EXPECT_THAT(Check({"--base=HEAD^", "--lcov=../covered.dat"}),
              FieldsAre(0, HasSubstr("ok: 1 changed lines")));
}

// What dcfs tells bedrock's program: no report has a record of these files.
TEST_F(CheckTest, JudgesTheDirectoriesOfDcfs) {
  Put("repo/bench/a.cc", "int a;\n");
  Put("repo/dcfs/a.cc", "int a;\n");
  Put("repo/other/a.cc", "int a;\n");
  Put("repo/tools/kernel_bugs/b/a.c", "int a;\n");
  Put("repo/tools/parser_proof/proof_only/a.cc", "int a;\n");
  Put("repo/tools/sqlite_proof/proof_only/a.cc", "int a;\n");
  Commit();
  ScriptOutcome run = Check({"--base=HEAD^", "--lcov=../covered.dat"});
  EXPECT_EQ(run.exit_code, 1);
  EXPECT_THAT(run.output, HasSubstr("bench/a.cc: no coverage record"));
  EXPECT_THAT(run.output, HasSubstr("dcfs/a.cc: no coverage record"));
  EXPECT_THAT(run.output, HasSubstr("FAIL: 2 uncovered"));
}

// The presubmit gives a --prefix for each file that its coverage run judges.
TEST_F(CheckTest, APrefixTakesThePlaceOfTheDirectoriesOfDcfs) {
  Put("repo/dcfs/a.cc", "int a;\n");
  Put("repo/tools/a.cc", "int a;\nint b;\nint c;\n");
  Put("report.dat", "SF:dcfs/a.cc\nDA:1,1\nSF:tools/a.cc\nDA:3,0\n");
  Commit();
  EXPECT_THAT(
      Check({"--base=HEAD^", "--lcov=../report.dat", "--prefix=dcfs/a.cc"}),
      FieldsAre(0, HasSubstr("ok: 1 changed lines")));
  EXPECT_THAT(Check({"--base=HEAD^", "--lcov=../report.dat", "--prefix=dcfs/",
                     "--prefix=tools/"}),
              FieldsAre(1, HasSubstr("tools/a.cc:3: line has no hit")));
}

TEST_F(CheckTest, TheReportIsByDefaultThatOfTheLastCoverageRun) {
  // An old report where every other command builds is not read.
  Put("repo/bazel-out/_coverage/_coverage_report.dat", kCovered);
  EXPECT_THAT(Check({"--base=HEAD^"}),
              FieldsAre(2, HasSubstr("/bazel-coverage-out/_coverage/"
                                     "_coverage_report.dat")));
  Put("repo/bazel-coverage-out/_coverage/_coverage_report.dat", kUncovered);
  EXPECT_THAT(Check({"--base=HEAD^"}),
              FieldsAre(1, HasSubstr("line has no hit")));
}

TEST_F(CheckTest, ALineThatChangesNoBehaviourIsNotJudged) {
  Put("repo/tools/a.cc", "int a;\n  int b;  // indented\n");
  Commit();
  EXPECT_THAT(Check({"--base=HEAD^", "--lcov=../uncovered.dat"}),
              FieldsAre(0, HasSubstr("ok: 0 changed lines")));
}

TEST_F(CheckTest, TheUsersDiffAlgorithmChangesNothing) {
  // The anchors moved past the block, which is longer: patience keeps the
  // anchors and adds three lines, Myers keeps the block and adds two.
  constexpr std::string_view kBlock = "  Repeat();\n  Repeat();\n  Repeat();\n";
  constexpr std::string_view kAnchors = "  Alpha();\n  Beta();\n";
  Put("repo/tools/a.cc", absl::StrCat(kBlock, kAnchors));
  Commit();
  Put("repo/tools/a.cc", absl::StrCat(kAnchors, kBlock));
  Commit();
  auto added = [&](std::string_view algorithm) {
    int lines = 0;
    std::string diff = Git({"diff", "-U0", algorithm, "HEAD^", "HEAD"});
    for (std::string_view line : absl::StrSplit(diff, '\n')) {
      if (absl::StartsWith(line, "+ ")) ++lines;
    }
    return lines;
  };
  ASSERT_THAT(
      (std::vector{added("--patience"), added("--diff-algorithm=myers")}),
      ElementsAre(3, 2));
  for (std::string_view algorithm : {"myers", "patience", "histogram"}) {
    Git({"config", "diff.algorithm", algorithm});
    EXPECT_THAT(Check({"--base=HEAD^", "--lcov=../covered.dat"}),
                FieldsAre(0, HasSubstr("ok: 2 changed lines")))
        << algorithm;
  }
}

TEST_F(CheckTest, WithoutItsInputsThereIsNoVerdict) {
  Put("bad.dat", "SF:tools/a.cc\nDA:one,two\n");
  std::vector<std::pair<std::vector<std::string>, std::string>> cases = {
      {{}, "--base=REV, --lcov=REPORT"},
      {{"--base=HEAD^", "--nonsense"}, "no such option: --nonsense"},
      {{"--base=--output=x"}, "cannot start with -"},
      {{"--base=HEAD^", "--head=-p"}, "cannot start with -"},
      {{"--base=no-such-revision", "--lcov=../covered.dat"}, "git "},
      {{"--base=HEAD^", "--lcov=../bad.dat"}, "the line 'DA:one,two'"},
  };
  for (const auto &[arguments, message] : cases) {
    EXPECT_THAT(Check(arguments), FieldsAre(2, HasSubstr(message)));
  }
  Put("repo/tools/a\"b.cc", "int a;\n");
  Commit();
  EXPECT_THAT(Check({"--base=HEAD^", "--lcov=../covered.dat"}),
              FieldsAre(2, HasSubstr("quoted file name")));
  std::pair<std::string, std::string> no_path[] = {{"PATH", "/none"}};
  EXPECT_THAT(RunScript(ScriptPathFromEnv("CHECK"),
                        {"--base=HEAD^", absl::StrCat("--workspace=", repo_),
                         "--lcov=../covered.dat"},
                        {.environment = no_path}),
              IsOkAndHolds(FieldsAre(2, HasSubstr("git"))));
  // Not run by Bazel, and not told where the checkout is.
  absl::StatusOr<ScriptOutcome> alone =
      RunScript(ScriptPathFromEnv("CHECK"), {"--base=HEAD^"});
  EXPECT_THAT(alone, IsOkAndHolds(FieldsAre(2, HasSubstr("no workspace"))));
  EXPECT_THAT(RunScript(ScriptPathFromEnv("CHECK"),
                        {"--base=HEAD^", absl::StrCat("--workspace=", repo_),
                         absl::StrCat("--lcov=", work_, "/covered.dat")}),
              IsOkAndHolds(FieldsAre(2, HasSubstr("quoted file name"))));
}

TEST_F(CheckTest, ItWritesNothingIntoTheTree) {
  EXPECT_THAT(Check({"--base=HEAD^", "--lcov=../uncovered.dat"}),
              FieldsAre(1, EndsWith("with its reason\n")));
  EXPECT_EQ(Git({"status", "--porcelain", "--ignored", "-uall"}), "");
}

// What CI runs is the one command, on the report it publishes, through the
// gate. The check makes the diff itself: no step makes one for it.
TEST(WorkflowTest, CiRunsTheCheckOnThePublishedReport) {
  ASSERT_OK_AND_ASSIGN(std::string workflow,
                       ScriptReadFile(ScriptPathFromEnv("WORKFLOW")));
  std::vector<std::string_view> commands;
  for (std::string_view line : absl::StrSplit(workflow, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (absl::StrContains(line,
                          "tools/bazel run //tools/diff_coverage:check")) {
      commands.push_back(line);
    }
  }
  EXPECT_THAT(commands,
              ElementsAre("run: tools/bazel run "
                          "//tools/diff_coverage:check -- --base=\"$BASE\" "
                          "--lcov=\"$PWD/ci-coverage/coverage.lcov\""));
  EXPECT_FALSE(absl::StrContains(workflow, "changes.diff"));
}

}  // namespace
}  // namespace dcfs
