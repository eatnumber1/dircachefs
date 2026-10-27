// SPDX-License-Identifier: MIT
// Unit tests of the test-first check (tools/test_first.h) over a scripted
// runner: no git and no Bazel is run.
#include "tools/test_first.h"

#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "dcfs/status.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::test_first {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;
using ::testing::StartsWith;
using ::testing::UnorderedElementsAre;

constexpr char kFirstSha[] = "1111111111111111111111111111111111111111";
constexpr char kLastSha[] = "2222222222222222222222222222222222222222";
constexpr char kParentSha[] = "0000000000000000000000000000000000000000";
// The tests that read the files (a test_suite is expanded by `tests`, so its
// members are intersected with the readers).
constexpr char kQuery[] =
    "tests(//...) ^ rdeps(//..., set(//dcfs:foo_test.cc "
    "//dcfs:testdata/case.txt))";
// The same for the test sources among them (not the test data).
constexpr char kSourceQuery[] =
    "tests(//...) ^ rdeps(//..., set(//dcfs:foo_test.cc))";

// chosen: an exit code that is neither 0 nor 3, the two RunQuery reads, so the
// query gives no answer and the check says so.
constexpr int kUnexpectedExit = 7;
// The layout of the scripted BUILD files (chosen; the tests read it back). The
// first statement, old_test, starts at kDefaultStartLine, and it is past the
// first few lines so the default is never line 1 by chance. A slice's new
// statements start at kSliceLine, kLaterSliceLine and kThirdSliceLine, and
// each fills kSliceLines lines.
constexpr int kDefaultStartLine = 10;
constexpr int kSliceLine = 20;
constexpr int kLaterSliceLine = 30;
constexpr int kThirdSliceLine = 40;
constexpr int kSliceLines = 5;
// A hunk from kSliceLine that reaches the last line of the second statement
// (kSpanLines), and one that reaches the last line of the third
// (kWideSpanLines).
constexpr int kSpanLines = kLaterSliceLine + kSliceLines - kSliceLine;
constexpr int kWideSpanLines = kThirdSliceLine + kSliceLines - kSliceLine;
// A line inside the default statement, and the line after it (chosen).
constexpr int kInsideLine = kDefaultStartLine + 2;
constexpr int kSecondInsideLine = kInsideLine + 1;
// The statement a test edits: the lines it fills before and after the edit
// (chosen).
constexpr int kStatementLines = 5;
constexpr int kEditedLines = 6;
// old_gen fills kOldGenLines lines from the default start (chosen). A blank
// line follows it, then the line after the blank, where an edit after the last
// rule or a first commit's rule lands; kBinaryAfterLine is the one after that.
constexpr int kOldGenLines = 5;
constexpr int kOldGenLastLine = kDefaultStartLine + kOldGenLines - 1;
constexpr int kBetweenRulesLine = kOldGenLastLine + 1;
constexpr int kLineAfterBlank = kBetweenRulesLine + 1;
constexpr int kBinaryAfterLine = kLineAfterBlank + 1;
constexpr int kBinaryLines = 4;
// A `for` block of a statement that spans lines 2 to 4 (chosen), and a line
// the slice adds in it.
constexpr int kBlockLines = 3;
constexpr int kBlockLine = 5;

std::string QueryLine(std::string_view expression) {
  return absl::StrCat(
      "bazel query --keep_going --output=label --color=no --curses=no ",
      expression);
}

CommandResult Exit(int exit_code, std::string output = "") {
  return {.exit_code = exit_code, .output = std::move(output)};
}

// A runner that answers the way git and Bazel would for one scripted step
// branch: `answers` maps a command line to its result, and `git checkout`
// moves `head`. `bazel test` answers by the commit checked out.
class ScriptedRunner : public CommandRunner {
 public:
  absl::StatusOr<CommandResult> Run(
      std::span<const std::string> argv) override {
    const std::string line = absl::StrJoin(argv, " ");
    calls.push_back(line);
    if (line.starts_with("git checkout -q ")) {
      if (failing_checkouts.contains(line)) return Exit(1, "cannot checkout");
      head = argv.back();
      return CommandResult{};
    }
    if (line.starts_with("bazel test ")) {
      if (auto at = test_lines.find(line); at != test_lines.end()) {
        return at->second;
      }
    }
    if (auto at = query_at_head.find(absl::StrCat(head, "|", line));
        at != query_at_head.end()) {
      return at->second;
    }
    if (line.starts_with("bazel test ")) {
      auto found = test_results.find(head);
      if (found == test_results.end()) {
        return InternalErrorBuilder() << "no scripted test result at " << head;
      }
      return found->second;
    }
    auto found = answers.find(line);
    if (found == answers.end()) {
      return InternalErrorBuilder() << "unscripted command: " << line;
    }
    return found->second;
  }

  // The checkouts, in order.
  std::vector<std::string> Checkouts() const {
    std::vector<std::string> out;
    for (const std::string &call : calls) {
      if (call.starts_with("git checkout ")) out.push_back(call);
    }
    return out;
  }

  absl::flat_hash_map<std::string, CommandResult> answers;
  absl::flat_hash_map<std::string, CommandResult> test_results;  // by commit
  // The result of one `bazel test` command line, before `test_results`.
  absl::flat_hash_map<std::string, CommandResult> test_lines;
  // The answer to a command while a commit is checked out ("sha|command"),
  // before `answers`.
  absl::flat_hash_map<std::string, CommandResult> query_at_head;
  absl::flat_hash_set<std::string>
      failing_checkouts;  // the whole `git checkout` line
  std::vector<std::string> calls;
  std::string head = "step-x";
};

// The listing buildozer gives for the BUILD file of a package.
std::string ListingLine(std::string_view package) {
  return absl::StrCat("buildozer print kind label startline endline attrs //",
                      package, ":*");
}

// The answers for a clean tree on branch step-x, a slice whose first commit
// adds dcfs/foo_test.cc and dcfs/testdata/case.txt, and the test target
// //dcfs:foo_test; the tests fail at the first commit and pass at the last.
ScriptedRunner HappyRunner() {
  ScriptedRunner r;
  r.answers["git status --porcelain"] = Exit(0, "");
  r.answers["git rev-parse --abbrev-ref HEAD"] = Exit(0, "step-x\n");
  r.answers["git rev-parse --verify FIRST^{commit}"] = Exit(0, kFirstSha);
  r.answers["git rev-parse --verify LAST^{commit}"] = Exit(0, kLastSha);
  r.answers[std::string("git merge-base --is-ancestor ") + kFirstSha + " " +
            kLastSha] = Exit(0, "");
  r.answers[std::string("git diff-tree --no-commit-id --name-status -r "
                        "--no-renames --root ") +
            kFirstSha] = Exit(0,
                              "A\tdcfs/foo_test.cc\n"
                              "A\tdcfs/testdata/case.txt\n"
                              "M\tdcfs/BUILD.bazel\n");
  r.answers[std::string("git cat-file -e ") + kFirstSha +
            ":dcfs/testdata/BUILD.bazel"] = Exit(kGitFatal, "");
  r.answers[std::string("git cat-file -e ") + kFirstSha + ":dcfs/BUILD.bazel"] =
      Exit(0, "");
  r.answers[absl::StrCat("git rev-list --parents -n 1 ", kFirstSha)] =
      Exit(0, absl::StrCat(kFirstSha, " ", kParentSha, "\n"));
  r.answers[absl::StrCat("git cat-file -e ", kParentSha, ":dcfs/BUILD.bazel")] =
      Exit(0, "");
  r.answers[ListingLine("dcfs")] = Exit(0, "");
  r.answers[QueryLine(kQuery)] = Exit(0, "//dcfs:foo_test\n");
  r.answers[QueryLine(kSourceQuery)] = Exit(0, "//dcfs:foo_test\n");
  r.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_test                                      FAILED in 9s\n"
           "[  FAILED  ] FooTest.Works (0 ms)\n"
           "[  FAILED  ] 1 test, listed below:\n"
           "[  FAILED  ] FooTest.Works\n");
  r.test_results[kLastSha] = Exit(
      0, "//dcfs:foo_test                                      PASSED in 9s\n");
  return r;
}

// An attribute of a rule that the check does not read by name: as it is
// written in the BUILD file and as buildozer prints it.
struct Attribute {
  Attribute(std::string name, std::string text, std::string printed)
      : name(std::move(name)),
        text(std::move(text)),
        printed(std::move(printed)) {}

  std::string name;
  std::string text;
  std::string printed;
};

// A rule of a BUILD file, with the answers buildozer's print commands give for
// it (a BUILD file is read as the statements it holds, not as Bazel loads it).
struct FileRule {
  std::string kind;
  std::string name;
  std::optional<std::vector<std::string>> srcs;
  std::string srcs_expression;  // srcs that are no list: a glob
  std::optional<std::vector<std::string>> visibility;
  std::string testonly;  // as printed ("True", "1"); empty: not set
  std::vector<Attribute> others;
  std::string comment;           // the lines above the statement
  int line = kDefaultStartLine;  // where the statement starts
  int lines = 0;  // how many lines it fills; 0: those of its text
};

std::string Printed(const std::vector<std::string> &list) {
  return absl::StrCat("[", absl::StrJoin(list, " "), "]");
}

// The statement as buildifier lays it out.
std::string TextOf(const FileRule &rule) {
  std::string text = absl::StrCat(rule.comment, rule.kind, "(\n    name = \"",
                                  rule.name, "\",\n");
  const auto list = [&](std::string_view attribute,
                        const std::vector<std::string> &entries) {
    if (entries.size() == 1) {
      absl::StrAppend(&text, "    ", attribute, " = [\"", entries[0], "\"],\n");
      return;
    }
    absl::StrAppend(&text, "    ", attribute, " = [\n");
    for (const std::string &entry : entries) {
      absl::StrAppend(&text, "        \"", entry, "\",\n");
    }
    absl::StrAppend(&text, "    ],\n");
  };
  if (rule.srcs.has_value()) list("srcs", *rule.srcs);
  if (!rule.srcs_expression.empty()) {
    absl::StrAppend(&text, "    srcs = ", rule.srcs_expression, ",\n");
  }
  if (!rule.testonly.empty()) {
    absl::StrAppend(&text, "    testonly = ", rule.testonly, ",\n");
  }
  if (rule.visibility.has_value()) list("visibility", *rule.visibility);
  for (const Attribute &other : rule.others) {
    absl::StrAppend(&text, "    ", other.name, " = ", other.text, ",\n");
  }
  return absl::StrCat(text, ")\n");
}

// What `buildozer print <what> <label>` says about the rule, for each `what`
// the rule has: its name and its text, and the attributes it sets.
std::vector<std::pair<std::string, std::string>> PrintsOf(
    const FileRule &rule) {
  std::vector<std::pair<std::string, std::string>> prints = {
      {"name", rule.name}, {"rule", TextOf(rule)}};
  if (rule.srcs.has_value()) prints.emplace_back("srcs", Printed(*rule.srcs));
  if (!rule.srcs_expression.empty()) {
    prints.emplace_back("srcs", rule.srcs_expression);
  }
  if (!rule.testonly.empty()) prints.emplace_back("testonly", rule.testonly);
  if (rule.visibility.has_value()) {
    prints.emplace_back("visibility", Printed(*rule.visibility));
  }
  for (const Attribute &other : rule.others) {
    prints.emplace_back(other.name, other.printed);
  }
  return prints;
}

// The line of `print kind label startline endline attrs` for the rule.
std::string ListingEntry(
    const FileRule &rule, std::string_view package,
    const std::vector<std::pair<std::string, std::string>> &prints) {
  std::vector<std::string> attributes;
  for (const auto &[what, output] : prints) {
    if (what != "rule") attributes.push_back(what);
  }
  const int lines =
      rule.lines > 0 ? rule.lines
                     : static_cast<int>(absl::c_count(TextOf(rule), '\n')) -
                           static_cast<int>(absl::c_count(rule.comment, '\n'));
  return absl::StrCat(rule.kind, " //", package, ":", rule.name, " ", rule.line,
                      " ", rule.line + lines - 1, " ", Printed(attributes),
                      "\n");
}

// Scripts what `buildozer print` says about the BUILD file of `package`: one
// line per rule, then each rule's own prints. While `sha` is checked out; at
// every commit when it is empty.
void ScriptBuildFile(ScriptedRunner &runner, std::string_view sha,
                     std::string_view package,
                     const std::vector<FileRule> &rules) {
  const auto script = [&](const std::string &command, std::string output) {
    if (sha.empty()) {
      runner.answers[command] = Exit(0, std::move(output));
    } else {
      runner.query_at_head[absl::StrCat(sha, "|", command)] =
          Exit(0, std::move(output));
    }
  };
  std::string listing;
  for (const FileRule &rule : rules) {
    const auto prints = PrintsOf(rule);
    for (const auto &[what, output] : prints) {
      script(absl::StrCat("buildozer print ", what, " //", package, ":",
                          rule.name),
             output);
    }
    absl::StrAppend(&listing, ListingEntry(rule, package, prints));
  }
  script(ListingLine(package), listing);
}

// The rules of the BUILD file `rules` describe, as the check reads them.
std::vector<BuildRule> Read(const std::vector<FileRule> &rules,
                            std::string_view package = "dcfs") {
  ScriptedRunner runner;
  ScriptBuildFile(runner, "", package, rules);
  return ReadBuildFile(runner, "buildozer", package).value();
}

// What the check refuses in a commit that turns the first file into the second.
std::vector<std::string> Violations(const std::vector<FileRule> &before,
                                    const std::vector<FileRule> &after) {
  return BuildRuleViolations(Read(before), Read(after), "dcfs");
}

// A statement with no `name` (exports_files, package, a macro call that sets
// none) is listed by buildozer under the package's label alone, and is no rule.
TEST(ReadBuildFileTest, AStatementWithoutANameIsNotARule) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[ListingLine("dcfs")] =
      Exit(0, "exports_files //dcfs 8 8 []\n");
  ASSERT_OK_AND_ASSIGN(std::vector<BuildRule> rules,
                       ReadBuildFile(runner, "buildozer", "dcfs"));
  EXPECT_THAT(rules, IsEmpty());
}

TEST(IsTestFileTest, RecognisesTests) {
  EXPECT_TRUE(IsTestFile("dcfs/foo_test.cc"));
  EXPECT_TRUE(IsTestFile("tools/foo_test.py"));
  EXPECT_TRUE(IsTestFile("test/qemu/guest/xattr.sh"));
  EXPECT_TRUE(IsTestFile("test/qemu/foo_test.sh"));
  EXPECT_TRUE(IsTestFile("tools/testdata/a/b.txt"));
  EXPECT_TRUE(IsTestFile("dcfs/testonly/files.cc"));
  EXPECT_TRUE(IsTestFile("formal/known_bugs/atime.cfg"));
  EXPECT_TRUE(IsTestFile("formal/limitations/x.cfg"));
  EXPECT_TRUE(IsTestFile("dcfs/BUILD.bazel"));
}

// Starlark tests: the repository's `*_test.bzl`
// (tools/warnings/flags_test.bzl, test/qemu/refusals_test.bzl), not any .bzl.
TEST(IsTestFileTest, RecognisesStarlarkTestsAndNothingElseStarlark) {
  EXPECT_TRUE(IsTestFile("tools/warnings/flags_test.bzl"));
  EXPECT_TRUE(IsTestFile("flags_test.bzl"));
  EXPECT_TRUE(IsTestFile("dcfs/testonly/helpers.bzl"));
  EXPECT_FALSE(IsTestFile("tools/warnings/flags.bzl"));
  EXPECT_FALSE(IsTestFile("tools/warnings/contest.bzl"));
  EXPECT_FALSE(IsTestFile("tools/warnings/flags_test.bzl.orig"));
}

// The clang-query and clang-tidy fixtures: every .cc under
// tools/style_matchers/ is input of the style checks' own tests.
TEST(IsTestFileTest, RecognisesMatcherAndTidyFixtures) {
  EXPECT_TRUE(IsTestFile("tools/style_matchers/banned_std_bad.cc"));
  EXPECT_TRUE(IsTestFile("tools/style_matchers/banned_std_good.cc"));
  EXPECT_TRUE(IsTestFile("tools/style_matchers/tidy_bad.cc"));
  EXPECT_TRUE(IsTestFile("tools/style_matchers/tidy_good.cc"));
  EXPECT_FALSE(IsTestFile("tools/style_matchers/banned_std.query"));
  EXPECT_FALSE(IsTestFile("tools/style_matchers/00_functions.query"));
  EXPECT_FALSE(IsTestFile("dcfs/banned_std_bad.cc"));
  EXPECT_FALSE(IsTestFile("tools/style_matchers_other/x_bad.cc"));
}

TEST(IsTestFileTest, RecognisesFormalModelCheckConfigurationsOnly) {
  EXPECT_TRUE(IsTestFile("formal/MC_foreman.cfg"));
  EXPECT_TRUE(IsTestFile("formal/MC_dcfs.cfg"));
  EXPECT_FALSE(IsTestFile("formal/foreman.cfg"));
  EXPECT_FALSE(IsTestFile("formal/MC_foreman.tla"));
  EXPECT_FALSE(IsTestFile("formal/MC_foreman.cfg.orig"));
  EXPECT_FALSE(IsTestFile("tools/MC_foreman.cfg"));
}

TEST(IsTestFileTest, RefusesCode) {
  EXPECT_FALSE(IsTestFile("dcfs/foo.cc"));
  EXPECT_FALSE(IsTestFile("dcfs/foo.h"));
  EXPECT_FALSE(IsTestFile("tools/test_first.cc"));
  EXPECT_FALSE(IsTestFile("tools/repo_shape.py"));
  EXPECT_FALSE(IsTestFile("docs/style.md"));
  EXPECT_FALSE(IsTestFile("formal/dcfs.tla"));
  EXPECT_FALSE(IsTestFile("dcfs/contest_runner.cc"));
}

TEST(ParseFailuresTest, GoogleTestNamesOnceEach) {
  EXPECT_THAT(
      ParseFailures("[  FAILED  ] FooTest.Works (0 ms)\n"
                    "[  FAILED  ] 2 tests, listed below:\n"
                    "[  FAILED  ] FooTest.Works\n"
                    "[  FAILED  ] BarTest.Breaks, where GetParam() = 3\n"),
      ElementsAre("FooTest.Works", "BarTest.Breaks"));
}

TEST(ParseFailuresTest, UnittestAndBazelSummary) {
  EXPECT_THAT(ParseFailures("FAIL: test_one (mod.Case.test_one)\n"
                            "ERROR: test_two (mod.Case.test_two)\n"
                            "//tools:thing_test            FAILED in 0.3s\n"
                            "//tools:other_test       TIMEOUT in 60.0s\n"
                            "//tools:good_test        PASSED in 1.0s\n"),
              ElementsAre("mod.Case.test_one", "mod.Case.test_two",
                          "//tools:thing_test", "//tools:other_test"));
}

TEST(ParseFailuresTest, NothingFailedIsEmpty) {
  EXPECT_THAT(ParseFailures("//tools:good_test PASSED in 1.0s\n"), IsEmpty());
}

TEST(CheckTest, AcceptsTestsThatFailFirstAndPassLast) {
  ScriptedRunner runner = HappyRunner();
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:foo_test"));
  EXPECT_EQ(report.at_first.outcome, Outcome::kTestsFailed);
  EXPECT_THAT(report.at_first.failing,
              ElementsAre("//dcfs:foo_test", "FooTest.Works"));
  EXPECT_EQ(report.at_last.outcome, Outcome::kPassed);
  // Left as found: the starting branch is checked out again.
  EXPECT_THAT(runner.Checkouts(),
              ElementsAre(std::string("git checkout -q --detach ") + kFirstSha,
                          std::string("git checkout -q --detach ") + kParentSha,
                          std::string("git checkout -q --detach ") + kFirstSha,
                          std::string("git checkout -q --detach ") + kLastSha,
                          "git checkout -q step-x"));
}

TEST(CheckTest, RunsBazelWithTheCallersFlags) {
  ScriptedRunner runner = HappyRunner();
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST",
                                      .last = "LAST",
                                      .bazel_flags = {"--config=fast"}}));
  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(runner.calls,
              Contains("bazel test --keep_going "
                       "--test_output=errors --color=no --curses=no "
                       "--config=fast //dcfs:foo_test"));
}

TEST(CheckTest, RejectsTestsThatPassAtTheFirstCommit) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] = Exit(0, "//dcfs:foo_test PASSED in 9s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_EQ(report.at_first.outcome, Outcome::kPassed);
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("passed at the first commit")));
  EXPECT_EQ(runner.Checkouts().back(), "git checkout -q step-x");
}

TEST(CheckTest, RejectsTestsThatStillFailAtTheLastCommit) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kLastSha] =
      Exit(kBazelTestsFailed, "[  FAILED  ] FooTest.Works (0 ms)\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_EQ(report.at_last.outcome, Outcome::kTestsFailed);
  EXPECT_THAT(report.at_last.failing, ElementsAre("FooTest.Works"));
  EXPECT_THAT(report.reasons, ElementsAre(HasSubstr("fail at the last")));
}

TEST(CheckTest, ABuildFailureAtTheFirstCommitCountsAsFailingAndIsLabelled) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] =
      Exit(1, "ERROR: dcfs/foo_test.cc: no member 'Bar'\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted());
  EXPECT_EQ(report.at_first.outcome, Outcome::kBuildFailed);
  EXPECT_THAT(FormatReport(report), HasSubstr("build failed"));
}

TEST(CheckTest, RejectsAFirstCommitThatTouchesCode) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[std::string("git diff-tree --no-commit-id --name-status -r "
                             "--no-renames --root ") +
                 kFirstSha] = Exit(0,
                                   "A\tdcfs/foo_test.cc\n"
                                   "M\tdcfs/foo.cc\n"
                                   "D\tdocs/old.md\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("dcfs/foo.cc"), HasSubstr("docs/old.md")));
  // Nothing was built or checked out.
  EXPECT_THAT(runner.Checkouts(), IsEmpty());
  EXPECT_THAT(runner.calls, Not(Contains(StartsWith("bazel"))));
}

TEST(CheckTest, RejectsAFirstCommitWithNoFiles) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[std::string("git diff-tree --no-commit-id --name-status -r "
                             "--no-renames --root ") +
                 kFirstSha] = Exit(0, "");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, ElementsAre(HasSubstr("touches no file")));
}

TEST(CheckTest, RejectsTestFilesNoTestTargetOwns) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[QueryLine(kQuery)] = Exit(0, "");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, ElementsAre(HasSubstr("no test target")));
  EXPECT_EQ(runner.Checkouts().back(), "git checkout -q step-x");
}

TEST(CheckTest, TestFilesAtTheRepositoryRootAreInPackageRoot) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[std::string("git diff-tree --no-commit-id --name-status -r "
                             "--no-renames --root ") +
                 kFirstSha] = Exit(0, "A\tx_test.py\n");
  runner.answers[std::string("git cat-file -e ") + kFirstSha + ":BUILD.bazel"] =
      Exit(0, "");
  runner.answers[QueryLine("tests(//...) ^ rdeps(//..., set(//:x_test.py))")] =
      Exit(0, "//:x_test\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_THAT(report.targets, ElementsAre("//:x_test"));
}

TEST(CheckTest, RefusesADirtyTreeBeforeTouchingGit) {
  ScriptedRunner runner = HappyRunner();
  runner.answers["git status --porcelain"] = Exit(0, " M dcfs/foo.cc\n");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("uncommitted")));
  EXPECT_THAT(runner.Checkouts(), IsEmpty());
}

TEST(CheckTest, RefusesAFirstCommitThatIsNotAnAncestorOfTheLast) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[std::string("git merge-base --is-ancestor ") + kFirstSha +
                 " " + kLastSha] = Exit(1, "");
  EXPECT_THAT(
      Check(runner, {.first = "FIRST", .last = "LAST"}),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("ancestor")));
  EXPECT_THAT(runner.Checkouts(), IsEmpty());
}

TEST(CheckTest, RestoresTheStartingCommitWhenDetached) {
  ScriptedRunner runner = HappyRunner();
  runner.head = "3333";
  runner.answers["git rev-parse --abbrev-ref HEAD"] = Exit(0, "HEAD\n");
  runner.answers["git rev-parse HEAD"] = Exit(0, "3333\n");
  ASSERT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}), IsOk());
  EXPECT_EQ(runner.Checkouts().back(), "git checkout -q 3333");
}

TEST(CheckTest, RestoresTheStartingBranchWhenBazelItselfBreaks) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] = Exit(2, "FATAL: bazel crashed\n");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 2")));
  EXPECT_EQ(runner.Checkouts().back(), "git checkout -q step-x");
}

std::string DiffTree() {
  return absl::StrCat(
      "git diff-tree --no-commit-id --name-status -r --no-renames --root ",
      kFirstSha);
}

TEST(CheckTest, AQueryThatCannotLoadAPackageAtTheFirstCommitIsABuildFailure) {
  // At the first commit the test's rule does not load (it needs a library the
  // code commit adds): the query is partial, and the target is found at the
  // last commit.
  ScriptedRunner runner = HappyRunner();
  runner.query_at_head[absl::StrCat(kFirstSha, "|", QueryLine(kQuery))] =
      Exit(kBazelPartialAnalysis,
           "ERROR: dcfs/BUILD.bazel:9:1: no such target '//dcfs:foo'\n");
  runner.query_at_head[absl::StrCat(kFirstSha, "|", QueryLine(kSourceQuery))] =
      Exit(kBazelPartialAnalysis,
           "ERROR: dcfs/BUILD.bazel:9:1: no such target '//dcfs:foo'\n");
  runner.test_results[kFirstSha] =
      Exit(1, "ERROR: dcfs/foo_test.cc:3:1: no such target '//dcfs:foo'\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:foo_test"));
  EXPECT_EQ(report.at_first.outcome, Outcome::kBuildFailed);
}

TEST(CheckTest, AQueryThatCannotLoadAPackageTheSliceDoesNotTouchIsNoVerdict) {
  // //other does not load, and the slice touches only //dcfs: the answer from
  // the packages that did load says nothing about the slice.
  ScriptedRunner runner = HappyRunner();
  runner.query_at_head[absl::StrCat(kFirstSha, "|", QueryLine(kQuery))] =
      Exit(kBazelPartialAnalysis,
           "ERROR: error loading package 'other'\n//dcfs:foo_test\n");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 3")));
  EXPECT_EQ(runner.Checkouts().back(), "git checkout -q step-x");
}

TEST(CheckTest, AFailingPackageIsNotATouchedOneByItsPrefix) {
  // dcfs_extra shares a prefix with the touched dcfs, a/dcfs a last directory,
  // and /elsewhere/dcfs is outside the workspace; none of them is it.
  for (const char *failing :
       {"ERROR: /ws/dcfs_extra/BUILD.bazel:1:1: no such target '//x:y'\n",
        "ERROR: /ws/a/dcfs/BUILD.bazel:1:1: no such target '//x:y'\n",
        "ERROR: /elsewhere/dcfs/BUILD.bazel:1:1: no such target '//x:y'\n",
        "ERROR: error loading package 'a/dcfs'\n"}) {
    ScriptedRunner runner = HappyRunner();
    runner.answers["bazel info workspace"] = Exit(0, "/ws\n");
    runner.query_at_head[absl::StrCat(kFirstSha, "|", QueryLine(kQuery))] =
        Exit(kBazelPartialAnalysis, failing);
    EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
                StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 3")))
        << failing;
  }
}

TEST(CheckTest, AWorkspaceThatCannotBeFoundLeavesTheQueryNoVerdict) {
  ScriptedRunner runner = HappyRunner();
  runner.answers["bazel info workspace"] = Exit(1, "no workspace");
  runner.query_at_head[absl::StrCat(kFirstSha, "|", QueryLine(kQuery))] =
      Exit(kBazelPartialAnalysis,
           "ERROR: /ws/dcfs/BUILD.bazel:1:1: no such target '//x:y'\n");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("workspace")));
  EXPECT_EQ(runner.Checkouts().back(), "git checkout -q step-x");
}

TEST(CheckTest, AQueryThatExitsThreeNamingNoPackageIsNoVerdict) {
  ScriptedRunner runner = HappyRunner();
  runner.query_at_head[absl::StrCat(kFirstSha, "|", QueryLine(kQuery))] =
      Exit(kBazelPartialAnalysis, "ERROR: something else went wrong\n");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 3")));
}

TEST(CheckTest, AQueryThatCannotLoadATouchedPackageNamedByItsPathIsPartial) {
  // Bazel names a BUILD file by its absolute path, and a package the slice
  // touches by name; the targets are found at the last commit.
  for (const char *failing :
       {"ERROR: /ws/dcfs/BUILD.bazel:9:1: no such target '//dcfs:foo'\n",
        "ERROR: error loading package 'dcfs': Unable to load package\n",
        "ERROR: no such package 'dcfs': BUILD file not found\n"}) {
    ScriptedRunner runner = HappyRunner();
    runner.answers["bazel info workspace"] = Exit(0, "/ws\n");
    runner.query_at_head[absl::StrCat(kFirstSha, "|", QueryLine(kQuery))] =
        Exit(kBazelPartialAnalysis, failing);
    runner
        .query_at_head[absl::StrCat(kFirstSha, "|", QueryLine(kSourceQuery))] =
        Exit(kBazelPartialAnalysis, failing);
    ASSERT_OK_AND_ASSIGN(Report report,
                         Check(runner, {.first = "FIRST", .last = "LAST"}));
    EXPECT_THAT(report.targets, ElementsAre("//dcfs:foo_test")) << failing;
  }
}

TEST(CheckTest, AnUnterminatedPackageNameIsNoVerdict) {
  ScriptedRunner runner = HappyRunner();
  runner.query_at_head[absl::StrCat(kFirstSha, "|", QueryLine(kQuery))] =
      Exit(kBazelPartialAnalysis, "ERROR: error loading package 'dcfs\n");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 3")));
}

TEST(CheckTest, ARootBuildFileNamedByItsPathIsThePackageRoot) {
  // The slice touches the root package, which an absolute path names as the
  // workspace itself.
  ScriptedRunner runner = HappyRunner();
  runner.answers[std::string("git diff-tree --no-commit-id --name-status -r "
                             "--no-renames --root ") +
                 kFirstSha] = Exit(0, "A\tx_test.py\n");
  runner.answers[std::string("git cat-file -e ") + kFirstSha + ":BUILD.bazel"] =
      Exit(0, "");
  runner.answers["bazel info workspace"] = Exit(0, "/ws\n");
  const std::string root_query =
      QueryLine("tests(//...) ^ rdeps(//..., set(//:x_test.py))");
  runner.answers[root_query] = Exit(0, "//:x_test\n");
  runner.query_at_head[absl::StrCat(kFirstSha, "|", root_query)] =
      Exit(kBazelPartialAnalysis,
           "ERROR: /ws/BUILD.bazel:1:1: no such target '//:lib'\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_THAT(report.targets, ElementsAre("//:x_test"));
}

TEST(CheckTest, ATargetThatPassesWhileAnotherFailsIsReportedNotRejected) {
  // //dcfs:data_test only reads the changed test data; its own sources did not
  // change, so it may pass at the first commit.
  ScriptedRunner runner = HappyRunner();
  runner.answers[QueryLine(kQuery)] =
      Exit(0, "//dcfs:foo_test\n//dcfs:data_test\n");
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:data_test                  PASSED in 1s\n"
           "//dcfs:foo_test                   FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(report.at_first.passed, ElementsAre("//dcfs:data_test"));
  EXPECT_THAT(FormatReport(report),
              HasSubstr("passed at first: //dcfs:data_test"));
}

TEST(CheckTest, RejectsATargetWhoseOwnSourceChangedAndStillPasses) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[QueryLine(kQuery)] =
      Exit(0, "//dcfs:foo_test\n//dcfs:data_test\n");
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_test                   PASSED in 1s\n"
           "//dcfs:data_test                  FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("//dcfs:foo_test passed at the first "
                                    "commit")));
}

// What Bazel answers for the tests that read dcfs/foo_test.cc when a lint-style
// test, //dcfs:lint_test, reads every source of the package as data: both are
// reverse dependencies, but only //dcfs:foo_test has the file in its srcs.
ScriptedRunner LintRunner() {
  ScriptedRunner runner = HappyRunner();
  runner.answers[QueryLine(kQuery)] =
      Exit(0, "//dcfs:foo_test\n//dcfs:lint_test\n");
  runner.answers[QueryLine(kSourceQuery)] =
      Exit(0, "//dcfs:foo_test\n//dcfs:lint_test\n");
  return runner;
}

// F200: a test that reads a changed source only as data is not a test whose
// own source changed, so it may pass at the first commit.
TEST(CheckTest, ATestThatOnlyReadsTheChangedSourceAsDataMayPass) {
  ScriptedRunner runner = LintRunner();
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_test                   FAILED in 1s\n"
           "//dcfs:lint_test                  PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_THAT(report.reasons, IsEmpty());
  EXPECT_THAT(report.at_first.passed, ElementsAre("//dcfs:lint_test"));
}

// F200: a test with the changed file in its srcs must fail at the first
// commit, and the lint-style test beside it is not named in the reason.
TEST(CheckTest, ATestWithTheChangedFileInItsSrcsMustFailEvenBesideALintTest) {
  ScriptedRunner runner = LintRunner();
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_test                   PASSED in 1s\n"
           "//dcfs:lint_test                  PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("//dcfs:foo_test passed at the first "
                                 "commit")));
  EXPECT_THAT(report.reasons, Not(Contains(HasSubstr("//dcfs:lint_test "
                                                     "passed at the first "
                                                     "commit"))));
}

// F200: `bazel run` holds its server's output-base lock while the tool runs, so
// a `bazel query` of the tool waits for itself (5 h 39 min in lane-5): the
// owners come from a graph Bazel built before the tool ran. Bazel is run for
// `bazel test` only.
TEST(CheckTest, StartsNoBazelButBazelTest) {
  ScriptedRunner runner = HappyRunner();
  ASSERT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}), IsOk());
  EXPECT_THAT(runner.calls, Contains(StartsWith("bazel test ")));
  for (const std::string &call : runner.calls) {
    if (call.starts_with("bazel ")) {
      EXPECT_THAT(call, StartsWith("bazel test ")) << call;
    }
  }
}

TEST(CheckTest, ABuildFailureNamingNeitherATestFileNorATargetIsRefused) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] = Exit(1, "ERROR: unrelated/BUILD:3: boom\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("name no test file or target")));
}

TEST(CheckTest, TheReportQuotesTheBuildErrorsForTheReviewerToConfirm) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] =
      Exit(1,
           "ERROR: dcfs/foo_test.cc:3:1: no member named 'Bar'\n"
           "ERROR: dcfs/foo_test.cc:4:1: no member named 'Baz'\n"
           "ERROR: a\nERROR: b\nERROR: c\nERROR: d\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_THAT(report.at_first.errors, SizeIs(5));
  const std::string text = FormatReport(report);
  EXPECT_THAT(text, HasSubstr("error: ERROR: dcfs/foo_test.cc:3:1"));
  EXPECT_THAT(text, HasSubstr("confirm the error names a symbol or target "
                              "the code commit adds"));
}

TEST(ParsePassedTest, ReadsPassedAndCachedTargets) {
  EXPECT_THAT(ParsePassed("//a:t   PASSED in 1s\n"
                          "//b:u   FAILED in 2s\n"
                          "//c:v   (cached) PASSED in 0.1s\n"),
              ElementsAre("//a:t", "//c:v"));
}

TEST(CheckErrorsTest, GitStatusFailing) {
  ScriptedRunner runner = HappyRunner();
  runner.answers["git status --porcelain"] =
      Exit(kGitFatal, "not a repository");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 128")));
}

TEST(CheckErrorsTest, UnknownRevision) {
  ScriptedRunner runner = HappyRunner();
  runner.answers["git rev-parse --verify LAST^{commit}"] =
      Exit(kGitFatal, "bad");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 128")));
  EXPECT_THAT(runner.Checkouts(), IsEmpty());
}

TEST(CheckErrorsTest, UnreadableDiffTree) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[DiffTree()] = Exit(0, "garbage\n");
  EXPECT_THAT(
      Check(runner, {.first = "FIRST", .last = "LAST"}),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("unreadable line")));
}

TEST(CheckErrorsTest, TestFileInNoBazelPackage) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[absl::StrCat("git cat-file -e ", kFirstSha,
                              ":dcfs/BUILD.bazel")] = Exit(kGitFatal, "");
  runner.answers[absl::StrCat("git cat-file -e ", kFirstSha, ":BUILD.bazel")] =
      Exit(kGitFatal, "");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("no Bazel package")));
}

TEST(CheckErrorsTest, QueryThatFailsOutright) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[QueryLine(kQuery)] = Exit(kUnexpectedExit, "server died");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 7")));
  EXPECT_EQ(runner.Checkouts().back(), "git checkout -q step-x");
}

TEST(CheckErrorsTest, CheckoutOfTheFirstCommitFailsAndTheBranchIsRestored) {
  ScriptedRunner runner = HappyRunner();
  runner.failing_checkouts.insert(
      absl::StrCat("git checkout -q --detach ", kFirstSha));
  EXPECT_THAT(
      Check(runner, {.first = "FIRST", .last = "LAST"}),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("cannot checkout")));
  EXPECT_EQ(runner.Checkouts().back(), "git checkout -q step-x");
}

TEST(CheckErrorsTest, RestoringTheBranchFailsAfterASuccessfulCheck) {
  ScriptedRunner runner = HappyRunner();
  runner.failing_checkouts.insert("git checkout -q step-x");
  EXPECT_THAT(
      Check(runner, {.first = "FIRST", .last = "LAST"}),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("cannot checkout")));
}

TEST(CheckErrorsTest, RestoringFailsAfterBazelBroke) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] = Exit(2, "FATAL: bazel crashed\n");
  runner.failing_checkouts.insert("git checkout -q step-x");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal,
                       AllOf(HasSubstr("exit 2"),
                             HasSubstr("restoring step-x failed"))));
}

TEST(BuildRuleViolationsTest, NewTestsAndTheirTestonlyPartsAreAllowed) {
  EXPECT_THAT(
      Violations(
          {},
          {{.kind = "sh_test", .name = "foo_test"},
           {.kind = "cc_binary", .name = "foo_test_bin", .testonly = "True"},
           {.kind = "qemu_cc_test", .name = "bar"}}),
      IsEmpty());
}

TEST(BuildRuleViolationsTest, AChangedTestSuiteIsAllowed) {
  EXPECT_THAT(
      Violations({{.kind = "test_suite",
                   .name = "every_test",
                   .others = {{"tests", "[]", "[]"}}}},
                 {{.kind = "test_suite",
                   .name = "every_test",
                   .others = {{"tests", "[\":foo_test\"]", "[:foo_test]"}}}}),
      IsEmpty());
}

TEST(BuildRuleViolationsTest, ANewLibraryThatIsNotTestonlyIsRefused) {
  EXPECT_THAT(Violations({}, {{.kind = "cc_library", .name = "helper"}}),
              ElementsAre(HasSubstr("//dcfs:helper (cc_library) is new")));
}

TEST(BuildRuleViolationsTest, ANewTestonlyLibraryIsAllowed) {
  EXPECT_THAT(
      Violations({},
                 {{.kind = "cc_library", .name = "helper", .testonly = "1"}}),
      IsEmpty());
}

TEST(BuildRuleViolationsTest, ACallOfAMacroIsARuleOfTheMacrosKind) {
  // Buildozer sees the statement, not the rules the macro makes: one named
  // *_test is a test, any other is as the macro's kind says.
  EXPECT_THAT(Violations({}, {{.kind = "my_macro", .name = "m"}}),
              ElementsAre(HasSubstr("//dcfs:m (my_macro)")));
  EXPECT_THAT(Violations({}, {{.kind = "qemu_cc_test", .name = "m"}}),
              IsEmpty());
}

TEST(BuildRuleViolationsTest, ChangingAProductionRuleIsRefused) {
  EXPECT_THAT(Violations({{.kind = "cc_library",
                           .name = "lib",
                           .others = {{"deps", "[]", "[]"}}}},
                         {{.kind = "cc_library",
                           .name = "lib",
                           .others = {{"deps", "[\"x\"]", "[x]"}}}}),
              ElementsAre(HasSubstr("//dcfs:lib (cc_library) is changed")));
}

TEST(BuildRuleViolationsTest, AChangedCommentOfAProductionRuleIsAChange) {
  // buildozer's text of a statement has the comments above it: the model is
  // the file's, and the check does not tell a comment from code in it.
  EXPECT_THAT(
      Violations(
          {{.kind = "cc_library", .name = "lib"}},
          {{.kind = "cc_library", .name = "lib", .comment = "# A note.\n"}}),
      ElementsAre(HasSubstr("//dcfs:lib")));
}

TEST(BuildRuleViolationsTest, ChangingVisibilityIsRefusedEvenOnATestRule) {
  EXPECT_THAT(
      Violations(
          {{.kind = "sh_test", .name = "t", .visibility = {{"//a:__pkg__"}}}},
          {{.kind = "sh_test", .name = "t", .visibility = {{"//b:__pkg__"}}}}),
      ElementsAre(HasSubstr("t changes visibility")));
}

TEST(BuildRuleViolationsTest, AddingASourceToATestIsAllowed) {
  EXPECT_THAT(
      Violations({{.kind = "sh_test", .name = "t", .srcs = {{"a"}}}},
                 {{.kind = "sh_test", .name = "t", .srcs = {{"a", "b"}}}}),
      IsEmpty());
}

TEST(BuildRuleViolationsTest, ATestFileAddedToAFilegroupsSrcsIsAllowed) {
  EXPECT_THAT(
      Violations({{.kind = "filegroup", .name = "sources", .srcs = {{"a.cc"}}}},
                 {{.kind = "filegroup",
                   .name = "sources",
                   .srcs = {{"a.cc", "b_test.cc"}}}}),
      IsEmpty());
  EXPECT_THAT(Violations({{.kind = "filegroup",
                           .name = "sources",
                           .srcs = {{"//dcfs:a.cc", "//dcfs:b_test.cc"}}}},
                         {{.kind = "filegroup",
                           .name = "sources",
                           .srcs = {{"//dcfs:a.cc"}}}}),
              IsEmpty());
}

TEST(BuildRuleViolationsTest, ATestFileAddedToAnEmptySrcsIsAllowed) {
  EXPECT_THAT(
      Violations(
          {{.kind = "filegroup", .name = "sources", .srcs = {{}}}},
          {{.kind = "filegroup", .name = "sources", .srcs = {{"a_test.cc"}}}}),
      IsEmpty());
}

TEST(BuildRuleViolationsTest, ATestFileOfAnotherPackageInSrcsIsAllowed) {
  EXPECT_THAT(
      Violations({{.kind = "filegroup", .name = "sources", .srcs = {{"a.cc"}}}},
                 {{.kind = "filegroup",
                   .name = "sources",
                   .srcs = {{"a.cc", "//tools:testdata/case.txt"}}}}),
      IsEmpty());
}

TEST(BuildRuleViolationsTest, ACodeFileAddedToAFilegroupsSrcsIsRefused) {
  EXPECT_THAT(
      Violations({{.kind = "filegroup", .name = "sources", .srcs = {{"a.cc"}}}},
                 {{.kind = "filegroup",
                   .name = "sources",
                   .srcs = {{"a.cc", "b.cc"}}}}),
      ElementsAre(HasSubstr("sources")));
  EXPECT_THAT(
      Violations({{.kind = "filegroup", .name = "sources", .srcs = {{"a.cc"}}}},
                 {{.kind = "filegroup",
                   .name = "sources",
                   .srcs = {{"a.cc", "b_test.cc"}},
                   .visibility = {{"//x:__pkg__"}}}}),
      ElementsAre(HasSubstr("sources changes")));  // visibility, not srcs
}

TEST(BuildRuleViolationsTest, ACodeFileSwappedForATestFileIsRefused) {
  EXPECT_THAT(
      Violations(
          {{.kind = "filegroup", .name = "sources", .srcs = {{"a.cc"}}}},
          {{.kind = "filegroup", .name = "sources", .srcs = {{"a_test.cc"}}}}),
      ElementsAre(HasSubstr("sources")));
}

TEST(BuildRuleViolationsTest, WideningVisibilityToATestonlyPackageIsRefused) {
  EXPECT_THAT(
      Violations(
          {{.kind = "filegroup",
            .name = "sources",
            .visibility = {{"//tools:__pkg__"}}}},
          {{.kind = "filegroup",
            .name = "sources",
            .visibility = {{"//tools:__pkg__", "//dcfs/testonly:__pkg__"}}}}),
      ElementsAre(HasSubstr("changes visibility")));
}

TEST(BuildRuleViolationsTest, ATestonlyDepAddedToAFilegroupIsRefused) {
  EXPECT_THAT(Violations({{.kind = "filegroup",
                           .name = "sources",
                           .srcs = {{"a.cc"}},
                           .others = {{"deps", "[]", "[]"}}}},
                         {{.kind = "filegroup",
                           .name = "sources",
                           .srcs = {{"a.cc"}},
                           .others = {{"deps", "[\"//dcfs/testonly:x\"]",
                                       "[//dcfs/testonly:x]"}}}}),
              ElementsAre(HasSubstr("sources")));
}

TEST(BuildRuleViolationsTest, ASrcsThatIsNoListChangingIsRefused) {
  EXPECT_THAT(Violations({{.kind = "filegroup",
                           .name = "sources",
                           .srcs_expression = "glob([\"*.cc\"])"}},
                         {{.kind = "filegroup",
                           .name = "sources",
                           .srcs_expression = "glob([\"*.h\"])"}}),
              ElementsAre(HasSubstr("sources")));
}

TEST(BuildRuleViolationsTest, AKindChangeWithATestSrcIsRefused) {
  EXPECT_THAT(
      Violations({{.kind = "cc_library", .name = "lib", .srcs = {{"a.cc"}}}},
                 {{.kind = "cc_binary",
                   .name = "lib",
                   .srcs = {{"a.cc", "b_test.cc"}}}}),
      ElementsAre(HasSubstr("lib")));
}

TEST(BuildRuleViolationsTest, ATestFileAddedToAProductionLibraryIsRefused) {
  EXPECT_THAT(
      Violations({{.kind = "cc_library", .name = "lib", .srcs = {{"a.cc"}}}},
                 {{.kind = "cc_library",
                   .name = "lib",
                   .srcs = {{"a.cc", "//dcfs/testonly:x.cc"}}}}),
      ElementsAre(HasSubstr("lib")));
}

TEST(BuildRuleViolationsTest, MovedRulesAreNotChangedRules) {
  EXPECT_THAT(Violations({{.kind = "cc_library", .name = "lib", .line = 10}},
                         {{.kind = "cc_library", .name = "lib", .line = 25}}),
              IsEmpty());
}

TEST(BuildRuleViolationsTest, RemovingAProductionRuleIsRefused) {
  EXPECT_THAT(Violations({{.kind = "cc_library", .name = "lib"}}, {}),
              ElementsAre(HasSubstr("//dcfs:lib (cc_library) is removed")));
}

TEST(BuildRuleViolationsTest, ARuleBecomingTestonlyWasProductionBefore) {
  EXPECT_THAT(
      Violations({{.kind = "cc_library", .name = "lib"}},
                 {{.kind = "cc_library", .name = "lib", .testonly = "True"}}),
      ElementsAre(HasSubstr("lib")));
}

TEST(BuildRuleViolationsTest, TheRootPackageQualifiesNoName) {
  EXPECT_THAT(BuildRuleViolations(
                  {}, Read({{.kind = "cc_library", .name = "helper"}}, ""), ""),
              ElementsAre(HasSubstr("helper (cc_library)")));
}

TEST(CheckTest, RejectsABuildFileThatAddsAProductionLibrary) {
  ScriptedRunner runner = HappyRunner();
  ScriptBuildFile(runner, kFirstSha, "dcfs",
                  {{.kind = "cc_library", .name = "helper"}});
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, ElementsAre(HasSubstr("//dcfs:helper")));
  EXPECT_EQ(runner.Checkouts().back(), "git checkout -q step-x");
}

TEST(CheckTest, ABuildFileNewAtTheFirstCommitHasNothingToCompareWith) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[absl::StrCat("git cat-file -e ", kParentSha,
                              ":dcfs/BUILD.bazel")] = Exit(kGitFatal, "");
  ScriptBuildFile(runner, kFirstSha, "dcfs",
                  {{.kind = "sh_test", .name = "foo_test"}});
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted());
}

// The query for what depends on `label` (the new filegroup) and is neither a
// test nor testonly.
std::string NonTestUsersQuery(std::string_view label) {
  return QueryLine(absl::StrCat("rdeps(//..., ", label, ", 1) - ", label,
                                " - tests(//...) - attr(testonly, 1, //...)"));
}

const FileRule kFixtureFilegroup = {.kind = "filegroup",
                                    .name = "fixtures",
                                    .srcs_expression = "glob([\"*.cc\"])"};

TEST(BuildRuleViolationsTest, ANewFilegroupUsedOnlyByTestsIsAllowed) {
  const BuildRule used_by_tests = {
      .kind = "filegroup",
      .name = "fixtures",
      .non_test_users = std::vector<std::string>()};
  const BuildRule used_by_code = {.kind = "filegroup", .name = "fixtures"};
  EXPECT_THAT(BuildRuleViolations({}, {{used_by_tests}}, "dcfs"), IsEmpty());
  EXPECT_THAT(BuildRuleViolations({}, {{used_by_code}}, "dcfs"),
              ElementsAre(HasSubstr("//dcfs:fixtures (filegroup) is new")));
}

TEST(CheckTest, ATestsFirstCommitMayAddAFilegroupOnlyTestsUse) {
  ScriptedRunner runner = HappyRunner();
  ScriptBuildFile(runner, kFirstSha, "dcfs",
                  {{.kind = "sh_test", .name = "foo_test"}, kFixtureFilegroup});
  runner.answers[NonTestUsersQuery("//dcfs:fixtures")] = Exit(0, "");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_THAT(report.reasons, IsEmpty());
  EXPECT_THAT(runner.Checkouts().back(), "git checkout -q step-x");
}

TEST(CheckTest, ANewFilegroupAProductionRuleUsesIsRefused) {
  ScriptedRunner runner = HappyRunner();
  ScriptBuildFile(runner, kFirstSha, "dcfs",
                  {{.kind = "sh_test", .name = "foo_test"}, kFixtureFilegroup});
  runner.answers[NonTestUsersQuery("//dcfs:fixtures")] =
      Exit(0, "//dcfs:lib\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_THAT(report.reasons, ElementsAre(AllOf(HasSubstr("//dcfs:fixtures"),
                                                HasSubstr("//dcfs:lib"))));
}

TEST(CheckTest, ATestonlyFilegroupNeedsNoQueryOfItsUsers) {
  ScriptedRunner runner = HappyRunner();
  ScriptBuildFile(runner, kFirstSha, "dcfs",
                  {{.kind = "filegroup", .name = "fixtures", .testonly = "1"}});
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_THAT(report.reasons, IsEmpty());
  EXPECT_THAT(runner.calls,
              Not(Contains(HasSubstr("attr(testonly, 1, //...)"))));
}

TEST(CheckTest, BuildozerReadsTheTreeOfEachCommitAndRunsNoEditingCommand) {
  ScriptedRunner runner = HappyRunner();
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted());
  EXPECT_EQ(absl::c_count(runner.calls, ListingLine("dcfs")), 2);
  for (const std::string &call : runner.calls) {
    if (!call.starts_with("buildozer ")) continue;
    EXPECT_THAT(call, StartsWith("buildozer print "));
  }
}

TEST(CheckTest, TheCallersBuildozerIsTheOneRun) {
  ScriptedRunner runner = HappyRunner();
  runner.answers
      ["/pinned/buildozer print kind label startline endline attrs "
       "//dcfs:*"] = Exit(0, "");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST",
                                      .last = "LAST",
                                      .buildozer = "/pinned/buildozer"}));
  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(runner.calls, Contains(StartsWith("/pinned/buildozer print ")));
  EXPECT_THAT(runner.calls, Not(Contains(StartsWith("buildozer "))));
}

TEST(CheckTest, RejectsACommitThatOnlyChangesABuildFile) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[DiffTree()] = Exit(0, "M\tdcfs/BUILD.bazel\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, ElementsAre(HasSubstr("changes no test file")));
  EXPECT_THAT(runner.Checkouts(), IsEmpty());
  EXPECT_THAT(runner.calls, Not(Contains(StartsWith("bazel"))));
}

TEST(CheckTest, ADeletedTestFileIsNotQueried) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[DiffTree()] =
      Exit(0, "A\tdcfs/foo_test.cc\nD\tdcfs/old_test.cc\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted());
  for (const std::string &call : runner.calls) {
    EXPECT_THAT(call, Not(HasSubstr("old_test.cc")));
  }
}

TEST(CheckTest, ACommitThatOnlyChangesAMatcherFixtureIsTestsOnly) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[DiffTree()] =
      Exit(0, "M\ttools/style_matchers/banned_std_bad.cc\n");
  runner.answers[absl::StrCat("git cat-file -e ", kFirstSha,
                              ":tools/style_matchers/BUILD.bazel")] =
      Exit(0, "");
  runner
      .answers[QueryLine("tests(//...) ^ rdeps(//..., "
                         "set(//tools/style_matchers:banned_std_bad.cc))")] =
      Exit(0, "//tools:style_matchers_test\n");
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//tools:style_matchers_test            FAILED in 9s\n");
  runner.test_results[kLastSha] =
      Exit(0, "//tools:style_matchers_test            PASSED in 9s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_THAT(report.reasons, IsEmpty());
  EXPECT_THAT(report.targets, ElementsAre("//tools:style_matchers_test"));
}

TEST(CheckTest, ACommitThatOnlyDeletesTestsIsRejected) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[DiffTree()] = Exit(0, "D\tdcfs/old_test.cc\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, ElementsAre(HasSubstr("changes no test file")));
  EXPECT_THAT(runner.Checkouts(), IsEmpty());
}

// The last checkout, or empty when there was none (the tests below must fail
// rather than crash on code that never got that far).
std::string LastCheckout(const ScriptedRunner &runner) {
  const std::vector<std::string> checkouts = runner.Checkouts();
  return checkouts.empty() ? "" : checkouts.back();
}

TEST(CheckTest, OwnersAreFoundWithTestsWhichCoversAnyTestRule) {
  ScriptedRunner runner = HappyRunner();
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(runner.calls, Contains(QueryLine(kQuery)));
  for (const std::string &call : runner.calls) {
    EXPECT_THAT(call, Not(HasSubstr("kind(")));
  }
}

TEST(CheckTest, ATestSuiteExpandedByTestsDoesNotMakeItsOtherMembersOwners) {
  // //dcfs:suite holds reader_test, which reads the changed data, and
  // other_test, which does not: `tests(rdeps(...))` lists both, and a slice of
  // data only would be accepted on other_test failing.
  ScriptedRunner runner = HappyRunner();
  runner.answers[DiffTree()] = Exit(0, "A\tdcfs/testdata/case.txt\n");
  runner.answers[QueryLine(
      "tests(//...) ^ rdeps(//..., set(//dcfs:testdata/case.txt))")] =
      Exit(0, "//dcfs:reader_test\n");
  runner.answers[QueryLine(
      "tests(rdeps(//..., set(//dcfs:testdata/case.txt)))")] =
      Exit(0, "//dcfs:reader_test\n//dcfs:other_test\n");
  runner.test_lines[absl::StrCat(
      "bazel test --keep_going --test_output=errors --color=no --curses=no ",
      "//dcfs:reader_test //dcfs:other_test")] =
      Exit(kBazelTestsFailed,
           "//dcfs:other_test              FAILED in 1s\n"
           "//dcfs:reader_test             PASSED in 1s\n");
  runner.test_results[kFirstSha] =
      Exit(0, "//dcfs:reader_test             PASSED in 1s\n");
  runner.test_results[kLastSha] =
      Exit(0, "//dcfs:reader_test             PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:reader_test"));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, Contains(HasSubstr("every test passed")));
}

TEST(CheckTest, ABuildErrorNamingAnotherTargetWithTheSamePrefixIsRefused) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] =
      Exit(1, "ERROR: no such target '//dcfs:foo_test_extra'\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("name no test file or target")));
  // The target itself, quoted or at the end of a sentence, is named.
  for (const char *error : {"ERROR: no such target '//dcfs:foo_test'\n",
                            "ERROR: could not build //dcfs:foo_test.\n"}) {
    ScriptedRunner named = HappyRunner();
    named.test_results[kFirstSha] = Exit(1, error);
    ASSERT_OK_AND_ASSIGN(Report found,
                         Check(named, {.first = "FIRST", .last = "LAST"}));
    EXPECT_TRUE(found.Accepted()) << error;
  }
}

TEST(CheckTest, ABuildErrorNamingAnotherFileWithTheSameNameInsideIsRefused) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] = Exit(1,
                                        "ERROR: dcfs/foo_test.cc.orig:3:1: x\n"
                                        "ERROR: olddcfs/foo_test.cc:3:1: y\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("name no test file or target")));
}

std::string RbuildfilesLine(std::string_view paths) {
  return absl::StrCat(
      "bazel query --keep_going --universe_scope=//... --output=label "
      "--color=no --curses=no rbuildfiles(",
      paths, ")");
}

// The rules of dcfs/BUILD.bazel at the parent and at the first commit.
void ScriptDcfsRules(ScriptedRunner &runner,
                     const std::vector<FileRule> &parent,
                     const std::vector<FileRule> &first) {
  ScriptBuildFile(runner, kParentSha, "dcfs", parent);
  ScriptBuildFile(runner, kFirstSha, "dcfs", first);
}

// The `@@` line of a hunk of `git diff -U0` that adds `count` lines from line
// `first` of the new file.
std::string Hunk(int first, int count) {
  return absl::StrCat(
      "@@ -", first - 1, ",0 +", first, ",", count, " @@\n",
      absl::StrJoin(std::vector<std::string>(count, "+  x"), "\n"), "\n");
}

// A hunk that adds these lines from line `first`.
std::string Hunk(int first, std::initializer_list<std::string_view> added) {
  std::string text = absl::StrCat("@@ -", first - 1, ",0 +", first, ",",
                                  added.size(), " @@\n");
  for (std::string_view line : added) absl::StrAppend(&text, "+", line, "\n");
  return text;
}

// A hunk that deletes these lines, which were below line `after` (new file).
std::string DeletedHunk(int after,
                        std::initializer_list<std::string_view> gone) {
  std::string text =
      absl::StrCat("@@ -", after + 1, ",", gone.size(), " +", after, ",0 @@\n");
  for (std::string_view line : gone) absl::StrAppend(&text, "-", line, "\n");
  return text;
}

// What `git diff-tree -p -U0` prints for dcfs/BUILD.bazel in the first commit:
// the hunks, which say which lines of the file the commit touched.
void ScriptDcfsHunks(ScriptedRunner &runner,
                     std::initializer_list<std::string> hunks) {
  runner.answers[absl::StrCat(
      "git diff-tree -p -U0 --no-commit-id --no-renames --root ", kFirstSha,
      " -- dcfs/BUILD.bazel")] =
      Exit(0, absl::StrCat("diff --git a/dcfs/BUILD.bazel b/dcfs/BUILD.bazel\n"
                           "--- a/dcfs/BUILD.bazel\n+++ b/dcfs/BUILD.bazel\n",
                           absl::StrJoin(hunks, "")));
}

// The package's old_test (line 10), and the test the slice adds: lines 20
// to 24.
FileRule OldTest() { return {.kind = "sh_test", .name = "old_test"}; }
FileRule FooAnalysisTest() {
  return {.kind = "foo_test",
          .name = "foo_analysis_test",
          .line = kSliceLine,
          .lines = kSliceLines};
}

// A slice that adds the Starlark test file dcfs/foo_test.bzl and calls its
// rule in dcfs/BUILD.bazel (lines 20 to 24) as //dcfs:foo_analysis_test, below
// the package's old_test (line 10). dcfs/BUILD.bazel is the only package that
// loads the file.
ScriptedRunner BzlRunner() {
  ScriptedRunner r = HappyRunner();
  r.answers[DiffTree()] = Exit(0,
                               "A\tdcfs/foo_test.bzl\n"
                               "M\tdcfs/BUILD.bazel\n");
  r.answers[RbuildfilesLine("dcfs/foo_test.bzl")] =
      Exit(0, "//dcfs:BUILD.bazel\n");
  r.answers[QueryLine("tests(//dcfs:all)")] =
      Exit(0, "//dcfs:foo_analysis_test\n//dcfs:old_test\n");
  ScriptDcfsRules(r, {OldTest()}, {OldTest(), FooAnalysisTest()});
  ScriptDcfsHunks(r, {Hunk(kSliceLine, kSliceLines)});
  r.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_analysis_test       FAILED in 1s\n"
           "//dcfs:old_test                PASSED in 1s\n");
  r.test_results[kLastSha] =
      Exit(0,
           "//dcfs:foo_analysis_test       PASSED in 1s\n"
           "//dcfs:old_test                PASSED in 1s\n");
  return r;
}

TEST(CheckTest, AStarlarkTestSliceWhoseNewTestFailsFirstIsAccepted) {
  ScriptedRunner runner = BzlRunner();
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets,
              ElementsAre("//dcfs:foo_analysis_test", "//dcfs:old_test"));
  EXPECT_THAT(report.at_first.failing, ElementsAre("//dcfs:foo_analysis_test"));
  EXPECT_EQ(LastCheckout(runner), "git checkout -q step-x");
}

TEST(CheckTest, AStarlarkTestFileIsOwnedByTheTestsOfEveryPackageLoadingIt) {
  // rbuildfiles names the BUILD files that load it, directly or through
  // another .bzl; `rdeps` cannot, because a .bzl file is no target.
  ScriptedRunner runner = BzlRunner();
  runner.answers[RbuildfilesLine("dcfs/foo_test.bzl")] =
      Exit(0, "//dcfs:BUILD.bazel\n//test/qemu:BUILD.bazel\n");
  runner.answers[QueryLine("tests(//dcfs:all + //test/qemu:all)")] =
      Exit(0, "//dcfs:foo_analysis_test\n//test/qemu:q_test\n");
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_analysis_test       FAILED in 1s\n"
           "//test/qemu:q_test             PASSED in 1s\n");
  runner.test_results[kLastSha] = Exit(0, "//test/qemu:q_test PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets,
              ElementsAre("//dcfs:foo_analysis_test", "//test/qemu:q_test"));
}

TEST(CheckTest, StarlarkAndOtherTestFilesAreOwnedTogether) {
  ScriptedRunner runner = BzlRunner();
  runner.answers[DiffTree()] = Exit(0,
                                    "A\tdcfs/foo_test.cc\n"
                                    "A\tdcfs/foo_test.bzl\n"
                                    "A\tdcfs/bar_test.bzl\n"
                                    "M\tdcfs/BUILD.bazel\n");
  // The query language takes a comma-separated list: `rbuildfiles(a b)` is a
  // syntax error (exit 2). A package that loads both is named once.
  runner.answers[RbuildfilesLine("dcfs/foo_test.bzl,dcfs/bar_test.bzl")] =
      Exit(0, "//dcfs:BUILD.bazel\n//dcfs:BUILD.bazel\n");
  runner.answers[QueryLine(
      "(tests(//...) ^ rdeps(//..., set(//dcfs:foo_test.cc))) + "
      "tests(//dcfs:all)")] =
      Exit(0, "//dcfs:foo_test\n//dcfs:foo_analysis_test\n");
  runner.answers[QueryLine(kSourceQuery)] = Exit(0, "//dcfs:foo_test\n");
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_test                FAILED in 1s\n"
           "//dcfs:foo_analysis_test       FAILED in 1s\n");
  runner.test_results[kLastSha] = Exit(0, "//dcfs:foo_test PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets,
              ElementsAre("//dcfs:foo_test", "//dcfs:foo_analysis_test"));
}

TEST(CheckTest, AnyStarlarkFileThatIsATestFileIsOwnedByItsLoaders) {
  // A .bzl under testonly/ is a test file, and no target, like a *_test.bzl.
  ScriptedRunner runner = BzlRunner();
  runner.answers[DiffTree()] = Exit(0,
                                    "A\tdcfs/testonly/helpers.bzl\n"
                                    "M\tdcfs/BUILD.bazel\n");
  runner.answers[RbuildfilesLine("dcfs/testonly/helpers.bzl")] =
      Exit(0, "//dcfs:BUILD.bazel\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets,
              ElementsAre("//dcfs:foo_analysis_test", "//dcfs:old_test"));
}

TEST(CheckTest, AStarlarkFileLoadedByNoPackageHasNoOwner) {
  ScriptedRunner runner = BzlRunner();
  runner.answers[RbuildfilesLine("dcfs/foo_test.bzl")] = Exit(0, "");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, ElementsAre(HasSubstr("no test target")));
}

TEST(CheckTest, AFailureOfALoaderTestTheSliceDoesNotAddIsNotCredited) {
  // old_test is in a package that loads the file, but no statement of the
  // slice adds or changes it.
  ScriptedRunner runner = BzlRunner();
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_analysis_test       PASSED in 1s\n"
           "//dcfs:old_test                FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails at the first")));
}

TEST(CheckTest, AStarlarkTestThatPassesAtTheFirstCommitIsRefused) {
  ScriptedRunner runner = BzlRunner();
  runner.test_results[kFirstSha] =
      Exit(0,
           "//dcfs:foo_analysis_test       PASSED in 1s\n"
           "//dcfs:old_test                PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails at the first")));
}

TEST(CheckTest, ATestOfAPackageWhoseBuildFileDidNotChangeIsNotCredited) {
  // //test/qemu:foo_analysis_test has the name of a statement the slice adds,
  // in a package whose BUILD file the slice does not touch.
  ScriptedRunner runner = BzlRunner();
  runner.answers[RbuildfilesLine("dcfs/foo_test.bzl")] =
      Exit(0, "//dcfs:BUILD.bazel\n//test/qemu:BUILD.bazel\n");
  runner.answers[QueryLine("tests(//dcfs:all + //test/qemu:all)")] =
      Exit(0, "//dcfs:foo_analysis_test\n//test/qemu:foo_analysis_test\n");
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_analysis_test       PASSED in 1s\n"
           "//test/qemu:foo_analysis_test  FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails at the first")));
}

TEST(CheckTest, ATestWhoseNameOnlyBoundsAChangedStatementsNameIsNotCredited) {
  // `foo` is a prefix of the added `foo_bar` and a suffix of the added
  // `bar_foo`; it is neither.
  ScriptedRunner runner = BzlRunner();
  runner.answers[QueryLine("tests(//dcfs:all)")] =
      Exit(0, "//dcfs:foo\n//dcfs:foo_bar\n//dcfs:bar_foo\n");
  ScriptDcfsRules(runner, {{.kind = "sh_test", .name = "foo"}},
                  {{.kind = "sh_test", .name = "foo"},
                   {.kind = "foo_test",
                    .name = "foo_bar",
                    .line = kSliceLine,
                    .lines = kSliceLines},
                   {.kind = "foo_test",
                    .name = "bar_foo",
                    .line = kLaterSliceLine,
                    .lines = kSliceLines}});
  ScriptDcfsHunks(runner, {Hunk(kSliceLine, kSpanLines)});
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo                     FAILED in 1s\n"
           "//dcfs:foo_bar                 PASSED in 1s\n"
           "//dcfs:bar_foo                 PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails at the first")));
}

TEST(CheckTest, ATestAMacroMakesIsCreditedOnlyUnderTheStatementsName) {
  // buildozer sees the statement `x` and not the rules the macro makes, so a
  // test the macro names x_inner is no target the slice's statements add by
  // name: the known limit of the syntax-level model (25.83, S3).
  ScriptedRunner runner = BzlRunner();
  runner.answers[QueryLine("tests(//dcfs:all)")] = Exit(0, "//dcfs:x_inner\n");
  ScriptDcfsRules(runner,
                  {{.kind = "x_test", .name = "x", .lines = kStatementLines}},
                  {{.kind = "x_test",
                    .name = "x",
                    .others = {{"args", "[\"a\"]", "[a]"}},
                    .lines = kEditedLines}});
  ScriptDcfsHunks(runner, {Hunk(kInsideLine, 1)});
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:x_inner                 FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails at the first")));
}

TEST(CheckTest, ABuildFileOfAPackageThatDoesNotLoadIsReviewedAtTheFirstCommit) {
  // The package does not load (the test file needs what the code adds), so
  // Bazel shows none of its rules and every query of it fails; buildozer reads
  // the statements of the file, and the production library the commit adds is
  // judged, without asking Bazel.
  ScriptedRunner runner = BzlRunner();
  runner.query_at_head[absl::StrCat(kFirstSha, "|",
                                    RbuildfilesLine("dcfs/foo_test.bzl"))] =
      Exit(kBazelPartialAnalysis, "ERROR: error loading package 'dcfs'\n");
  ScriptDcfsRules(
      runner, {OldTest()},
      {OldTest(), {.kind = "cc_library", .name = "helper"}, FooAnalysisTest()});
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, ElementsAre(HasSubstr("//dcfs:helper")));
  EXPECT_THAT(runner.calls, Not(Contains(StartsWith("bazel"))));
  EXPECT_EQ(LastCheckout(runner), "git checkout -q step-x");
}

TEST(CheckTest, ATestRuleOfAPackageThatDoesNotLoadIsAllowedAtTheFirstCommit) {
  // The tests are then found at the last commit, where the package loads.
  ScriptedRunner runner = HappyRunner();
  for (const std::string &query :
       {std::string(kQuery), std::string(kSourceQuery)}) {
    runner.query_at_head[absl::StrCat(kFirstSha, "|", QueryLine(query))] =
        Exit(kBazelPartialAnalysis, "ERROR: error loading package 'dcfs'\n");
  }
  ScriptDcfsRules(runner, {OldTest()},
                  {OldTest(), {.kind = "cc_test", .name = "foo_test"}});
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:foo_test"));
}

TEST(CheckErrorsTest, ABuildFileThatBuildozerCannotParseIsNoVerdict) {
  ScriptedRunner runner = HappyRunner();
  runner.query_at_head[absl::StrCat(kFirstSha, "|", ListingLine("dcfs"))] =
      Exit(2, "dcfs/BUILD.bazel:3:1: syntax error\n");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 2")));
  EXPECT_EQ(LastCheckout(runner), "git checkout -q step-x");
}

TEST(CheckErrorsTest, ALineOfBuildozerThatCannotBeReadIsNoVerdict) {
  for (const char *listing :
       {"cc_test //dcfs:t 4\n", "cc_test dcfs:t 4 12 [name]\n",
        "cc_test //dcfs:t four 12 [name]\n", "cc_test //dcfs:t 4 12 name\n"}) {
    ScriptedRunner runner = HappyRunner();
    runner.query_at_head[absl::StrCat(kFirstSha, "|", ListingLine("dcfs"))] =
        Exit(0, listing);
    EXPECT_THAT(
        Check(runner, {.first = "FIRST", .last = "LAST"}),
        StatusIs(absl::StatusCode::kInternal, HasSubstr("unreadable line")))
        << listing;
  }
}

TEST(CheckErrorsTest, AnAttributeBuildozerCannotPrintIsNoVerdict) {
  ScriptedRunner runner = HappyRunner();
  runner.query_at_head[absl::StrCat(kFirstSha, "|", ListingLine("dcfs"))] =
      Exit(0, "cc_test //dcfs:t 4 12 [name testonly]\n");
  runner.query_at_head[absl::StrCat(kFirstSha,
                                    "|buildozer print rule //dcfs:t")] =
      Exit(0, "cc_test(name = \"t\")\n");
  runner.query_at_head[absl::StrCat(
      kFirstSha, "|buildozer print testonly //dcfs:t")] = Exit(2, "boom");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 2")));
}

TEST(CheckTest, AnRbuildfilesThatDoesNotLoadEverythingIsNoVerdict) {
  ScriptedRunner runner = BzlRunner();
  runner.query_at_head[absl::StrCat(kFirstSha, "|",
                                    RbuildfilesLine("dcfs/foo_test.bzl"))] =
      Exit(kBazelPartialAnalysis,
           "ERROR: error loading package 'dcfs'\n//dcfs:BUILD.bazel\n");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 3")));
  EXPECT_EQ(LastCheckout(runner), "git checkout -q step-x");
}

TEST(CheckTest, ATestsQueryThatDoesNotLoadEverythingIsNoVerdictForStarlark) {
  ScriptedRunner runner = BzlRunner();
  runner.query_at_head[absl::StrCat(kFirstSha, "|",
                                    QueryLine("tests(//dcfs:all)"))] =
      Exit(kBazelPartialAnalysis,
           "ERROR: error loading package 'dcfs'\n//dcfs:old_test\n");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 3")));
  EXPECT_EQ(LastCheckout(runner), "git checkout -q step-x");
}

TEST(CheckTest,
     AStarlarkQueryNamingAnAbsolutePathIsNoVerdictWithoutAskingBazel) {
  // A Starlark slice tolerates no package, so the workspace is not looked up.
  ScriptedRunner runner = BzlRunner();
  runner.query_at_head[absl::StrCat(kFirstSha, "|",
                                    QueryLine("tests(//dcfs:all)"))] =
      Exit(kBazelPartialAnalysis,
           "ERROR: /ws/dcfs/BUILD.bazel:9:1: no such target '//dcfs:foo'\n");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 3")));
  EXPECT_THAT(runner.calls, Not(Contains("bazel info workspace")));
}

TEST(CheckErrorsTest, RbuildfilesThatFailsOutright) {
  ScriptedRunner runner = BzlRunner();
  runner.answers[RbuildfilesLine("dcfs/foo_test.bzl")] =
      Exit(kUnexpectedExit, "server died");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 7")));
  EXPECT_EQ(LastCheckout(runner), "git checkout -q step-x");
}

TEST(CheckTest, ATestThatOnlyMovedWithTheLinesAboveItIsNotCredited) {
  // The statement moves with every line added above it; it is the same.
  ScriptedRunner runner = BzlRunner();
  FileRule added = FooAnalysisTest();
  added.line = kDefaultStartLine;
  FileRule moved = OldTest();
  moved.line = kSliceLine;
  ScriptDcfsRules(runner, {OldTest()}, {added, moved});
  ScriptDcfsHunks(runner, {Hunk(kDefaultStartLine, kSliceLines)});
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_analysis_test       PASSED in 1s\n"
           "//dcfs:old_test                FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails at the first")));
}

TEST(CheckTest, AStatementTheSliceLeftAloneIsNotCredited) {
  // The slice adds unrelated_test (line 30) and edits a .bzl that old_test
  // (line 10) is made by; a .bzl edit does not change old_test's statement.
  ScriptedRunner runner = BzlRunner();
  runner.answers[QueryLine("tests(//dcfs:all)")] =
      Exit(0, "//dcfs:old_test\n//dcfs:unrelated_test\n");
  ScriptDcfsRules(runner, {OldTest()},
                  {OldTest(),
                   {.kind = "sh_test",
                    .name = "unrelated_test",
                    .line = kLaterSliceLine,
                    .lines = kSliceLines}});
  ScriptDcfsHunks(runner, {Hunk(kLaterSliceLine, kSliceLines)});
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:old_test                FAILED in 1s\n"
           "//dcfs:unrelated_test          PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails at the first")));
}

TEST(CheckTest, ATouchedTestThatPassesWhileAnotherTouchedTestFailsIsRefused) {
  ScriptedRunner runner = BzlRunner();
  runner.answers[QueryLine("tests(//dcfs:all)")] =
      Exit(0, "//dcfs:foo_analysis_test\n//dcfs:foo_b_test\n");
  ScriptDcfsRules(runner, {OldTest()},
                  {OldTest(),
                   FooAnalysisTest(),
                   {.kind = "foo_test",
                    .name = "foo_b_test",
                    .line = kLaterSliceLine,
                    .lines = kSliceLines}});
  ScriptDcfsHunks(runner, {Hunk(kSliceLine, kSpanLines)});
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_analysis_test       FAILED in 1s\n"
           "//dcfs:foo_b_test              PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("//dcfs:foo_b_test passed at the first")));
}

TEST(CheckTest, AnOwnTargetThatTimedOutIsRefusedWhileAnotherOneFailed) {
  ScriptedRunner runner = BzlRunner();
  runner.answers[QueryLine("tests(//dcfs:all)")] =
      Exit(0, "//dcfs:foo_analysis_test\n//dcfs:foo_b_test\n");
  ScriptDcfsRules(runner, {OldTest()},
                  {OldTest(),
                   FooAnalysisTest(),
                   {.kind = "foo_test",
                    .name = "foo_b_test",
                    .line = kLaterSliceLine,
                    .lines = kSliceLines}});
  ScriptDcfsHunks(runner, {Hunk(kSliceLine, kSpanLines)});
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_analysis_test       FAILED in 1s\n"
           "//dcfs:foo_b_test              TIMEOUT in 60.0s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("//dcfs:foo_b_test did not fail at the "
                                    "first commit")));
}

TEST(CheckTest, OwnTargetsThatFailedToBuildOrWereNotRunAreRefusedByName) {
  ScriptedRunner runner = BzlRunner();
  runner.answers[QueryLine("tests(//dcfs:all)")] = Exit(
      0, "//dcfs:foo_analysis_test\n//dcfs:foo_b_test\n//dcfs:foo_c_test\n");
  ScriptDcfsRules(runner, {OldTest()},
                  {OldTest(),
                   FooAnalysisTest(),
                   {.kind = "foo_test",
                    .name = "foo_b_test",
                    .line = kLaterSliceLine,
                    .lines = kSliceLines},
                   {.kind = "foo_test",
                    .name = "foo_c_test",
                    .line = kThirdSliceLine,
                    .lines = kSliceLines}});
  ScriptDcfsHunks(runner, {Hunk(kSliceLine, kWideSpanLines)});
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_analysis_test       FAILED in 1s\n"
           "//dcfs:foo_b_test              FAILED TO BUILD\n"
           "//dcfs:foo_c_test              NO STATUS\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(
      report.reasons,
      UnorderedElementsAre(
          HasSubstr("//dcfs:foo_b_test did not fail at the first commit"),
          HasSubstr("//dcfs:foo_c_test did not fail at the first commit")));
}

TEST(CheckTest, ATimeoutDoesNotCreditATest) {
  ScriptedRunner runner = BzlRunner();
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_analysis_test       TIMEOUT in 60.0s\n"
           "//dcfs:old_test                PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails at the first")));
}

TEST(CheckTest, AFailureToBuildDoesNotCreditATest) {
  ScriptedRunner runner = BzlRunner();
  runner.test_results[kFirstSha] =
      Exit(1,
           "ERROR: /w/dcfs/BUILD.bazel:20:1: Analysis of target "
           "'//dcfs:foo_analysis_test' failed\n"
           "//dcfs:foo_analysis_test       FAILED TO BUILD\n"
           "//dcfs:old_test                NO STATUS\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails at the first")));
}

TEST(CheckTest, ADeletedStarlarkTestFileIsRefused) {
  ScriptedRunner runner = BzlRunner();
  runner.answers[DiffTree()] = Exit(0,
                                    "A\tdcfs/foo_test.bzl\n"
                                    "D\tdcfs/old_test.bzl\n"
                                    "M\tdcfs/BUILD.bazel\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("deleting a Starlark test file is no "
                                    "tests-first slice")));
}

TEST(CheckTest, ABuildErrorNamingAnUnrelatedLoaderTestIsRefused) {
  // old_test is in a package that loads the file, but it is not a test of the
  // slice.
  ScriptedRunner runner = BzlRunner();
  runner.test_results[kFirstSha] =
      Exit(1, "ERROR: no such target '//dcfs:old_test'\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("name no test file or target")));
}

TEST(CheckTest, ABuildErrorNamingALongerTargetOfTheSliceIsRefused) {
  // The tests fail with a `FAILED in` line, so only the build error is at
  // issue: `//dcfs:foo_analysis_test/sub` is a longer target name. And
  // `x/dcfs/foo_test.bzl` ends with the changed file's path, which is how an
  // absolute path names it.
  ScriptedRunner runner = BzlRunner();
  runner.test_results[kFirstSha] =
      Exit(1,
           "ERROR: no such target '//dcfs:foo_analysis_test/sub'\n"
           "//dcfs:foo_analysis_test       FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("name no test file or target")));
  ScriptedRunner suffix = BzlRunner();
  suffix.test_results[kFirstSha] =
      Exit(1,
           "ERROR: x/dcfs/foo_test.bzl:3:1: boom\n"
           "//dcfs:foo_analysis_test       FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report found,
                       Check(suffix, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(found.Accepted()) << FormatReport(found);
}

TEST(CheckTest, AnUnexpectedLabelFromRbuildfilesIsNoVerdict) {
  for (const char *label : {"@other//pkg:BUILD.bazel", "//dcfs:BUILD",
                            "//dcfs:foo.bzl", "//dcfs"}) {
    ScriptedRunner runner = BzlRunner();
    runner.answers[RbuildfilesLine("dcfs/foo_test.bzl")] =
        Exit(0, absl::StrCat(label, "\n"));
    EXPECT_THAT(
        Check(runner, {.first = "FIRST", .last = "LAST"}),
        StatusIs(absl::StatusCode::kInternal, HasSubstr("unexpected label")))
        << label;
  }
}

// ---- A statement ends where buildozer says -----------------------------
//
// The statement at lines 10 to 14 is old_gen, a test that fails at the first
// commit. Its text changed (the comment above it, line 9), but no hunk the
// tests below script lies on its lines, so the slice did not edit it.
FileRule OldGen(std::string_view comment) {
  return {.kind = "sh_test",
          .name = "old_gen",
          .comment = std::string(comment),
          .lines = kOldGenLines};
}

ScriptedRunner GenRunner() {
  ScriptedRunner r = BzlRunner();
  r.answers[QueryLine("tests(//dcfs:all)")] = Exit(0, "//dcfs:old_gen\n");
  ScriptDcfsRules(r, {OldGen("# old\n")}, {OldGen("# new\n")});
  r.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:old_gen                 FAILED in 1s\n");
  r.test_results[kLastSha] =
      Exit(0, "//dcfs:old_gen                 PASSED in 1s\n");
  return r;
}

void ExpectNothingIsAdded(ScriptedRunner &runner) {
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails")));
}

// The first commit adds a testonly binary at `line`, after the statement.
void AddBinary(ScriptedRunner &r, int line) {
  ScriptDcfsRules(r, {OldGen("# old\n")},
                  {OldGen("# new\n"),
                   {.kind = "sh_binary",
                    .name = "helper",
                    .testonly = "1",
                    .line = line,
                    .lines = kBinaryLines}});
}

TEST(CheckTest, ACommentBetweenRulesDoesNotCreditTheRuleAbove) {
  ScriptedRunner runner = GenRunner();
  AddBinary(runner, kLineAfterBlank);
  ScriptDcfsHunks(runner,
                  {Hunk(kBetweenRulesLine,
                        {"# a helper", "sh_binary(", "    name = \"helper\",",
                         "    testonly = 1,", ")"})});
  ExpectNothingIsAdded(runner);
}

TEST(CheckTest, AnAssignmentBetweenRulesDoesNotCreditTheRuleAbove) {
  ScriptedRunner runner = GenRunner();
  AddBinary(runner, kBinaryAfterLine);
  ScriptDcfsHunks(runner,
                  {Hunk(kBetweenRulesLine,
                        {"EXTRA = [\"a\"]", "", "sh_binary(",
                         "    name = \"helper\",", "    testonly = 1,", ")"})});
  ExpectNothingIsAdded(runner);
}

TEST(CheckTest, ADeletionBetweenRulesDoesNotCreditTheRuleAbove) {
  ScriptedRunner runner = GenRunner();
  ScriptDcfsHunks(runner, {DeletedHunk(kOldGenLastLine, {"EXTRA = 1"})});
  ExpectNothingIsAdded(runner);
}

TEST(CheckTest, AnEditAfterTheLastRuleDoesNotCreditIt) {
  ScriptedRunner runner = GenRunner();
  ScriptDcfsHunks(runner, {Hunk(kLineAfterBlank, {"EXTRA = 1"})});
  ExpectNothingIsAdded(runner);
}

TEST(CheckTest, ABlankLineBetweenRulesDoesNotCreditTheRuleAbove) {
  ScriptedRunner runner = GenRunner();
  ScriptDcfsHunks(runner, {Hunk(kBetweenRulesLine, {""})});
  ExpectNothingIsAdded(runner);
}

TEST(CheckTest, ACommentInsideTheStatementDoesNotCreditIt) {
  ScriptedRunner runner = GenRunner();
  ScriptDcfsHunks(runner, {Hunk(kInsideLine, {"    # a note"})});
  ExpectNothingIsAdded(runner);
}

TEST(CheckTest, ADeletionInsideTheStatementCreditsIt) {
  ScriptedRunner runner = GenRunner();
  ScriptDcfsHunks(runner, {DeletedHunk(kInsideLine, {"    arg3 = 1,"})});
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
}

TEST(CheckTest, AChangedLineInsideTheStatementCreditsIt) {
  // The guard of the cases above: a code line of the statement itself.
  ScriptedRunner runner = GenRunner();
  ScriptDcfsHunks(runner, {Hunk(kSecondInsideLine, {"    arg3 = 2,"})});
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
}

// A hunk that removes and adds these lines, from line `first` of the new file.
std::string ReplacedHunk(int first,
                         std::initializer_list<std::string_view> gone,
                         std::initializer_list<std::string_view> added) {
  std::string text = absl::StrCat("@@ -", first, ",", gone.size(), " +", first,
                                  ",", added.size(), " @@\n");
  for (std::string_view line : gone) absl::StrAppend(&text, "-", line, "\n");
  for (std::string_view line : added) absl::StrAppend(&text, "+", line, "\n");
  return text;
}

TEST(CheckTest, ALineAfterARulesCloseInsideABlockDoesNotCreditTheRule) {
  // foo_analysis_test is called in a `for` block, lines 2 to 4 (where
  // buildozer says the statement ends: at its `)`), and the slice adds line 5,
  // `    extra = "b"`, in the block. The rule changed through its .bzl alone.
  ScriptedRunner runner = BzlRunner();
  FileRule before = FooAnalysisTest();
  FileRule after = FooAnalysisTest();
  before.comment = "# before\n";
  after.comment = "# after\n";
  before.line = after.line = 2;
  before.lines = after.lines = kBlockLines;
  ScriptDcfsRules(runner, {OldTest(), before}, {OldTest(), after});
  ScriptDcfsHunks(runner, {Hunk(kBlockLine, {"    extra = \"b\""})});
  ExpectNothingIsAdded(runner);
}

TEST(CheckTest,
     ACommentChangedNextToACodeLineOutsideTheStatementDoesNotCreditIt) {
  // One hunk replaces a comment and adds a code line. The comment is the last
  // line of the statement (lines 10 to 14 as the listing has them) and the
  // code line is below it: the only code of the hunk is outside the statement.
  ScriptedRunner runner = GenRunner();
  ScriptDcfsHunks(runner, {ReplacedHunk(kOldGenLastLine, {"    # old"},
                                        {"    # new", "    extra = \"b\""})});
  ExpectNothingIsAdded(runner);
}

TEST(CheckTest, AHunkOfACommentAndACodeLineInsideTheStatementCreditsIt) {
  ScriptedRunner runner = GenRunner();
  ScriptDcfsHunks(runner, {ReplacedHunk(kInsideLine, {"    # old"},
                                        {"    # new", "    arg3 = 2,"})});
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
}

TEST(CheckTest, ACodeLineReplacedByACommentInsideTheStatementCreditsIt) {
  ScriptedRunner runner = GenRunner();
  ScriptDcfsHunks(runner, {ReplacedHunk(kInsideLine, {"    arg3 = 1,"},
                                        {"    # arg3 gone"})});
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
}

TEST(CheckTest, ACachedFailureAndARepeatedFailureCreditATest) {
  for (const char *line :
       {"//dcfs:foo_analysis_test       (cached) FAILED in 0.2s\n",
        "//dcfs:foo_analysis_test       FAILED in 2 out of 3 in 1.0s\n"}) {
    ScriptedRunner runner = BzlRunner();
    runner.test_results[kFirstSha] = Exit(kBazelTestsFailed, line);
    ASSERT_OK_AND_ASSIGN(Report report,
                         Check(runner, {.first = "FIRST", .last = "LAST"}));
    EXPECT_TRUE(report.Accepted()) << line << FormatReport(report);
  }
}

TEST(CheckTest, AFlakyTestDoesNotCreditATest) {
  // Bazel's summary for a test that failed and then passed.
  ScriptedRunner runner = BzlRunner();
  runner.test_results[kFirstSha] = Exit(
      0, "//dcfs:foo_analysis_test  FLAKY, failed in 1 out of 3 in 1.0s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails")));
}

TEST(FormatReportTest, QuotesTheFailingNamesForTheMergeRecord) {
  ScriptedRunner runner = HappyRunner();
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  const std::string text = FormatReport(report);
  EXPECT_THAT(text, HasSubstr("test-first: ACCEPTED"));
  EXPECT_THAT(text, HasSubstr("targets: //dcfs:foo_test"));
  EXPECT_THAT(text, HasSubstr("at first (111111111111): tests failed"));
  EXPECT_THAT(text, HasSubstr("  failing: FooTest.Works"));
  EXPECT_THAT(text, HasSubstr("at last (222222222222): passed"));
}

TEST(FormatReportTest, NamesTheReasonsOfARejection) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] = Exit(0, "//dcfs:foo_test PASSED in 9s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  const std::string text = FormatReport(report);
  EXPECT_THAT(text, HasSubstr("test-first: REJECTED"));
  EXPECT_THAT(text, HasSubstr("passed at the first commit"));
}

}  // namespace
}  // namespace dcfs::test_first
