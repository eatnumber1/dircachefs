// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Unit tests of the test-first check (tools/test_first.h) over a scripted
// runner: no git and no Bazel is run.
#include "tools/test_first.h"

#include <cstddef>
#include <initializer_list>
#include <iterator>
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
#include "absl/strings/str_split.h"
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
using ::testing::EndsWith;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Matcher;
using ::testing::Not;
using ::testing::SizeIs;
using ::testing::StartsWith;
using ::testing::UnorderedElementsAre;

constexpr char kFirstSha[] = "1111111111111111111111111111111111111111";
constexpr char kLastSha[] = "2222222222222222222222222222222222222222";
constexpr char kParentSha[] = "0000000000000000000000000000000000000000";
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

CommandResult Exit(int exit_code, std::string output = "") {
  return {.exit_code = exit_code, .output = std::move(output)};
}

// A rule of the test graph (//tools:test_graph) Bazel builds before the tool
// runs, as the genquery's XML writes it.
struct GraphRule {
  std::string name;  // the label
  std::vector<std::string> srcs;
  std::vector<std::string> inputs;  // what it reads, srcs apart
  bool is_test = true;
  bool testonly = false;
  std::string generator;  // empty: the name after the colon
};

// A test that has `srcs` in its own srcs and reads `data` besides.
GraphRule TestRule(std::string name, std::vector<std::string> srcs = {},
                   std::vector<std::string> data = {}) {
  return {.name = std::move(name),
          .srcs = std::move(srcs),
          .inputs = std::move(data)};
}

std::string GraphXml(const std::vector<GraphRule> &rules) {
  std::string xml = "<query>\n";
  for (const GraphRule &rule : rules) {
    std::string generator = rule.generator.empty()
                                ? rule.name.substr(rule.name.find(':') + 1)
                                : rule.generator;
    absl::StrAppend(&xml, R"(    <rule class="x_test" location="l:1:1" name=")",
                    rule.name, "\">\n",
                    R"(        <string name="generator_name" value=")",
                    generator, "\"/>\n");
    if (rule.testonly) {
      absl::StrAppend(&xml,
                      "        <boolean name=\"testonly\" value=\"true\"/>\n");
    }
    absl::StrAppend(&xml, "        <list name=\"srcs\">\n");
    for (const std::string &src : rule.srcs) {
      absl::StrAppend(&xml, R"(            <label value=")", src, "\"/>\n");
    }
    absl::StrAppend(&xml, "        </list>\n");
    for (const std::string &src : rule.srcs) {
      absl::StrAppend(&xml, R"(        <rule-input name=")", src, "\"/>\n");
    }
    for (const std::string &input : rule.inputs) {
      absl::StrAppend(&xml, R"(        <rule-input name=")", input, "\"/>\n");
    }
    absl::StrAppend(&xml, "    </rule>\n");
  }
  return absl::StrCat(xml, "</query>\n");
}

std::string TestList(const std::vector<GraphRule> &rules) {
  std::string list;
  for (const GraphRule &rule : rules) {
    if (rule.is_test) absl::StrAppend(&list, rule.name, "\n");
  }
  return list;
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
    if (line.starts_with("rm -f ") || line.starts_with("cat ")) {
      return RunOnFiles(line, argv.back());
    }
    if (line.starts_with("bazel test ")) {
      // A run writes the files it is scripted to write.
      for (auto &[path, content] : written_by_test) files[path] = content;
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

  // `rm -f PATH` and `cat PATH` over `files`.
  CommandResult RunOnFiles(const std::string &line, const std::string &path) {
    if (line.starts_with("rm -f ")) {
      if (failing_removals.contains(line)) return Exit(1, "cannot remove");
      files.erase(path);
      return CommandResult{};
    }
    auto at = files.find(path);
    if (at == files.end()) return Exit(1, "no such file");
    return Exit(0, at->second);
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
  // The files `cat` reads and `rm -f` removes; `bazel test` writes
  // `written_by_test` into them. `failing_removals` are whole `rm -f` lines.
  absl::flat_hash_map<std::string, std::string> files;
  absl::flat_hash_map<std::string, std::string> written_by_test;
  absl::flat_hash_set<std::string> failing_removals;
  std::vector<std::string> calls;
  std::string head = "step-x";
  // The test graph Bazel built (the one the options carry).
  std::vector<GraphRule> graph;
  // The test graph of the last commit; empty: none is given.
  std::vector<GraphRule> last_graph;
};

// The options of a check of FIRST..LAST over the runner's test graph.
Options OptionsOf(const ScriptedRunner &runner) {
  // The scripted runner answers `bazel test` lines: it stands in for the gate.
  Options options = {.first = "FIRST",
                     .last = "LAST",
                     .bazel = {"bazel"},
                     .test_graph = GraphXml(runner.graph),
                     .test_list = TestList(runner.graph)};
  if (!runner.last_graph.empty()) {
    options.last_test_graph = GraphXml(runner.last_graph);
    options.last_test_list = TestList(runner.last_graph);
  }
  return options;
}

// The listing buildozer gives for the BUILD file of a package.
std::string ListingLine(std::string_view package) {
  return absl::StrCat("buildozer print kind label startline endline attrs //",
                      package, ":*");
}

// The listing of every call of the BUILD file of a package, named or not.
std::string CallsLine(std::string_view package) {
  return absl::StrCat("buildozer print kind startline endline //", package,
                      ":*");
}

// The answers for a clean tree on branch step-x, a slice whose first commit
// adds dcfs/foo_test.cc and dcfs/testdata/case.txt, and the test target
// //dcfs:foo_test; the tests fail at the first commit and pass at the last.
ScriptedRunner HappyRunner() {
  ScriptedRunner r;
  r.answers["git status --porcelain"] = Exit(0, "");
  r.answers["git rev-parse --abbrev-ref HEAD"] = Exit(0, "step-x\n");
  r.answers["git rev-parse --show-toplevel"] = Exit(0, "/ws\n");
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
  r.answers[CallsLine("dcfs")] = Exit(0, "");
  // The code after the first commit, which a slice with no test of its own
  // that fails nothing tests too: here, none.
  r.answers[absl::StrCat("git diff --name-status --no-renames ", kFirstSha, " ",
                         kLastSha)] = Exit(0, "");
  r.graph = {TestRule("//dcfs:foo_test", {"//dcfs:foo_test.cc"},
                      {"//dcfs:testdata/case.txt"})};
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

// The last line of the rule's statement.
int EndLine(const FileRule &rule) {
  int lines = rule.lines > 0
                  ? rule.lines
                  : static_cast<int>(absl::c_count(TextOf(rule), '\n')) -
                        static_cast<int>(absl::c_count(rule.comment, '\n'));
  return rule.line + lines - 1;
}

// The line of `print kind label startline endline attrs` for the rule.
std::string ListingEntry(
    const FileRule &rule, std::string_view package,
    const std::vector<std::pair<std::string, std::string>> &prints) {
  std::vector<std::string> attributes;
  for (const auto &[what, output] : prints) {
    if (what != "rule") attributes.push_back(what);
  }
  return absl::StrCat(rule.kind, " //", package, ":", rule.name, " ", rule.line,
                      " ", EndLine(rule), " ", Printed(attributes), "\n");
}

// A call buildozer lists among the calls of a BUILD file but not among its
// rules: its `name` is no string literal (a list comprehension's call, `name =
// "t_%s" % case`), or it names none.
struct FileCall {
  std::string kind;
  int line = kDefaultStartLine;  // where the call starts
  int lines = kSliceLines;       // how many lines it fills
};

// Scripts what `buildozer print` says about the BUILD file of `package`: one
// line per rule, then each rule's own prints, and the listing of its calls, the
// rules' and `calls`. While `sha` is checked out; at every commit when it is
// empty.
void ScriptBuildFile(ScriptedRunner &runner, std::string_view sha,
                     std::string_view package,
                     const std::vector<FileRule> &rules,
                     const std::vector<FileCall> &calls = {}) {
  const auto script = [&](const std::string &command, std::string output) {
    if (sha.empty()) {
      runner.answers[command] = Exit(0, std::move(output));
    } else {
      runner.query_at_head[absl::StrCat(sha, "|", command)] =
          Exit(0, std::move(output));
    }
  };
  std::string listing;
  std::string call_listing;
  for (const FileRule &rule : rules) {
    const auto prints = PrintsOf(rule);
    for (const auto &[what, output] : prints) {
      script(absl::StrCat("buildozer print ", what, " //", package, ":",
                          rule.name),
             output);
    }
    absl::StrAppend(&listing, ListingEntry(rule, package, prints));
    absl::StrAppend(&call_listing, rule.kind, " ", rule.line, " ",
                    EndLine(rule), "\n");
  }
  for (const FileCall &call : calls) {
    absl::StrAppend(&call_listing, call.kind, " ", call.line, " ",
                    call.line + call.lines - 1, "\n");
  }
  script(ListingLine(package), listing);
  script(CallsLine(package), call_listing);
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
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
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
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, [&] {
                         Options options = OptionsOf(runner);
                         options.bazel_flags = {"--config=fast"};
                         return options;
                       }()));
  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(runner.calls,
              Contains("bazel test --keep_going "
                       "--test_output=errors --color=no --curses=no "
                       "--config=fast //dcfs:foo_test"));
}

TEST(CheckTest, RejectsTestsThatPassAtTheFirstCommit) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] = Exit(0, "//dcfs:foo_test PASSED in 9s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_EQ(report.at_first.outcome, Outcome::kPassed);
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("passed at the first commit")));
  EXPECT_EQ(runner.Checkouts().back(), "git checkout -q step-x");
}

// The `bazel test` commands the runner was given, in order.
std::vector<std::string> BazelTests(const ScriptedRunner &runner) {
  std::vector<std::string> tests;
  for (const std::string &call : runner.calls) {
    if (call.starts_with("bazel test ")) tests.push_back(call);
  }
  return tests;
}

// The `bazel test` line of the check for `targets`, with no caller's flags.
std::string TestLine(std::string_view targets) {
  return absl::StrCat(
      "bazel test --keep_going --test_output=errors --color=no --curses=no ",
      targets);
}

TEST(CheckTest, TheFirstStageRunsOnlyTheTestsTheSliceAddsOrChanges) {
  // bar_test reads the slice's data file but is not the slice's own: it runs
  // once, at the last commit, beside foo_test.
  ScriptedRunner runner = HappyRunner();
  runner.graph.push_back(TestRule("//dcfs:bar_test", {"//dcfs:bar_test.cc"},
                                  {"//dcfs:testdata/case.txt"}));
  runner.test_results[kLastSha] =
      Exit(0,
           "//dcfs:bar_test                PASSED in 1s\n"
           "//dcfs:foo_test                PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets,
              ElementsAre("//dcfs:bar_test", "//dcfs:foo_test"));
  EXPECT_THAT(BazelTests(runner),
              ElementsAre(TestLine("//dcfs:foo_test"),
                          TestLine("//dcfs:bar_test //dcfs:foo_test")));
}

TEST(CheckTest, TheLastStageRunsTheTestsOfTheCodeOnce) {
  // baz_test reads only dcfs/foo.cc, which the code after the first commit
  // changes: it runs at the last commit, not the first, beside foo_test.
  ScriptedRunner runner = HappyRunner();
  runner.answers[absl::StrCat("git diff --name-status --no-renames ", kFirstSha,
                              " ", kLastSha)] = Exit(0, "M\tdcfs/foo.cc\n");
  runner.answers[absl::StrCat("git cat-file -e ", kLastSha,
                              ":dcfs/BUILD.bazel")] = Exit(0, "");
  runner.graph.push_back(
      TestRule("//dcfs:baz_test", {"//dcfs:baz_test.cc"}, {"//dcfs:foo.cc"}));
  runner.test_results[kLastSha] =
      Exit(0,
           "//dcfs:baz_test                PASSED in 1s\n"
           "//dcfs:foo_test                PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets,
              ElementsAre("//dcfs:baz_test", "//dcfs:foo_test"));
  EXPECT_THAT(BazelTests(runner),
              ElementsAre(TestLine("//dcfs:foo_test"),
                          TestLine("//dcfs:baz_test //dcfs:foo_test")));
}

TEST(CheckTest, ATestOfTheCodeThatFailsAtTheLastCommitIsRefused) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[absl::StrCat("git diff --name-status --no-renames ", kFirstSha,
                              " ", kLastSha)] = Exit(0, "M\tdcfs/foo.cc\n");
  runner.answers[absl::StrCat("git cat-file -e ", kLastSha,
                              ":dcfs/BUILD.bazel")] = Exit(0, "");
  runner.graph.push_back(
      TestRule("//dcfs:baz_test", {"//dcfs:baz_test.cc"}, {"//dcfs:foo.cc"}));
  runner.test_results[kLastSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:baz_test                FAILED in 1s\n"
           "//dcfs:foo_test                PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.at_last.failed, ElementsAre("//dcfs:baz_test"));
  EXPECT_THAT(report.reasons, Contains(HasSubstr("fail at the last")));
}

// The code after the first commit: `diff` is what `git diff --name-status`
// prints for it.
void ScriptCode(ScriptedRunner &runner, CommandResult diff) {
  runner.answers[absl::StrCat("git diff --name-status --no-renames ", kFirstSha,
                              " ", kLastSha)] = std::move(diff);
}

TEST(CheckTest, TheTestsOfADeletedFileAreReadAtTheFirstCommit) {
  // dcfs/gone.cc is deleted: its label is read at the first commit (the last
  // has no answer for it), and its readers come from the first commit's graph,
  // those the last commit still has.
  ScriptedRunner runner = HappyRunner();
  ScriptCode(runner, Exit(0, "D\tdcfs/gone.cc\n"));
  runner.graph.push_back(
      TestRule("//dcfs:baz_test", {"//dcfs:baz_test.cc"}, {"//dcfs:gone.cc"}));
  runner.graph.push_back(TestRule("//dcfs:gone_test", {"//dcfs:gone_test.cc"},
                                  {"//dcfs:gone.cc"}));
  runner.last_graph = {TestRule("//dcfs:foo_test", {"//dcfs:foo_test.cc"},
                                {"//dcfs:testdata/case.txt"}),
                       TestRule("//dcfs:baz_test", {"//dcfs:baz_test.cc"})};
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(BazelTests(runner),
              ElementsAre(TestLine("//dcfs:foo_test"),
                          TestLine("//dcfs:baz_test //dcfs:foo_test")));
}

TEST(CheckTest, AChangedFileInNoPackageHasNoTests) {
  ScriptedRunner runner = HappyRunner();
  ScriptCode(runner, Exit(0, "M\tNOTES\n"));
  runner.answers[absl::StrCat("git cat-file -e ", kLastSha, ":BUILD.bazel")] =
      Exit(kGitFatal, "");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(BazelTests(runner), ElementsAre(TestLine("//dcfs:foo_test"),
                                              TestLine("//dcfs:foo_test")));
}

TEST(CheckTest, AFileOfTheCodeWhosePackageCannotBeReadIsNoVerdict) {
  ScriptedRunner runner = HappyRunner();
  ScriptCode(runner, Exit(0, "M\tdcfs/foo.cc\n"));
  // git cat-file at the last commit has no scripted answer: an error.
  EXPECT_THAT(Check(runner, OptionsOf(runner)), Not(IsOk()));
}

TEST(CheckTest, AFailingDiffOfTheCodeIsNoVerdict) {
  ScriptedRunner runner = HappyRunner();
  ScriptCode(runner, Exit(kGitFatal, "fatal: bad revision\n"));
  EXPECT_THAT(Check(runner, OptionsOf(runner)), Not(IsOk()));
}

TEST(CheckTest, TheTestsOfTheCodeComeFromTheLastCommitsGraph) {
  // The code adds new_code_test, which reads dcfs/foo.cc: main's graph lacks
  // it, the last commit's has it, and it runs there.
  ScriptedRunner runner = HappyRunner();
  ScriptCode(runner, Exit(0, "M\tdcfs/foo.cc\n"));
  runner.answers[absl::StrCat("git cat-file -e ", kLastSha,
                              ":dcfs/BUILD.bazel")] = Exit(0, "");
  runner.last_graph = runner.graph;
  runner.last_graph.push_back(TestRule(
      "//dcfs:new_code_test", {"//dcfs:new_code_test.cc"}, {"//dcfs:foo.cc"}));
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(BazelTests(runner),
              ElementsAre(TestLine("//dcfs:foo_test"),
                          TestLine("//dcfs:foo_test //dcfs:new_code_test")));
}

// A slice whose first commit changes only a data file that foo_test reads, so
// it has no test of its own. The commits after it change dcfs/foo.cc, which
// baz_test reads.
ScriptedRunner DataOnlyRunner() {
  ScriptedRunner r = HappyRunner();
  r.answers[absl::StrCat(
      "git diff-tree --no-commit-id --name-status -r --no-renames --root ",
      kFirstSha)] = Exit(0, "M\tdcfs/testdata/case.txt\n");
  r.answers[absl::StrCat("git diff --name-status --no-renames ", kFirstSha, " ",
                         kLastSha)] = Exit(0, "M\tdcfs/foo.cc\n");
  r.answers[absl::StrCat("git cat-file -e ", kLastSha, ":dcfs/BUILD.bazel")] =
      Exit(0, "");
  r.graph = {
      TestRule("//dcfs:foo_test", {"//dcfs:foo_test.cc"},
               {"//dcfs:testdata/case.txt"}),
      TestRule("//dcfs:baz_test", {"//dcfs:baz_test.cc"}, {"//dcfs:foo.cc"})};
  r.query_at_head[absl::StrCat(kFirstSha, "|", TestLine("//dcfs:foo_test"))] =
      Exit(0, "//dcfs:foo_test                PASSED in 1s\n");
  r.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:baz_test                FAILED in 1s\n");
  r.test_results[kLastSha] =
      Exit(0,
           "//dcfs:baz_test                PASSED in 1s\n"
           "//dcfs:foo_test                PASSED in 1s\n");
  return r;
}

TEST(CheckTest, WhenNoReaderFailsAtTheFirstCommitTheCodesTestsDoNotRunThere) {
  // Only a data file that foo_test reads changes, and foo_test passes at the
  // first commit: the slice is refused. baz_test, which reads the code the
  // commits after it change, does not stand in for a failure: it runs once, at
  // the last commit, if there is one.
  ScriptedRunner runner = DataOnlyRunner();
  runner.test_results[kFirstSha] =
      Exit(0, "//dcfs:foo_test                PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("every test passed at the first commit")));
  EXPECT_THAT(BazelTests(runner), ElementsAre(TestLine("//dcfs:foo_test")));
  EXPECT_THAT(
      runner.Checkouts(),
      Not(Contains(absl::StrCat("git checkout -q --detach ", kLastSha))));
}

TEST(CheckTest, ADataOnlySliceRunsOnlyItsDirectReadersAtTheFirstCommit) {
  // foo_test lists the data file itself; via_test reaches it only through lib.
  // The red pass runs foo_test alone; via_test and baz_test (the code's
  // test) run once, at the last commit.
  ScriptedRunner runner = DataOnlyRunner();
  runner.graph.push_back(
      TestRule("//dcfs:lib", {"//dcfs:lib.cc"}, {"//dcfs:testdata/case.txt"}));
  runner.graph.back().is_test = false;
  runner.graph.push_back(
      TestRule("//dcfs:via_test", {"//dcfs:via_test.cc"}, {"//dcfs:lib"}));
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:foo_test                FAILED in 1s\n");
  runner.test_results[kLastSha] =
      Exit(0,
           "//dcfs:baz_test                PASSED in 1s\n"
           "//dcfs:foo_test                PASSED in 1s\n"
           "//dcfs:via_test                PASSED in 1s\n");
  runner.query_at_head.clear();
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(BazelTests(runner),
              ElementsAre(TestLine("//dcfs:foo_test"),
                          TestLine("//dcfs:baz_test //dcfs:foo_test "
                                   "//dcfs:via_test")));
}

TEST(CheckTest, ADataOnlySliceIsAcceptedWhenOneOfItsReadersFailsFirst) {
  // Not every reader need fail: reader_test does, other_reader_test passes.
  ScriptedRunner runner = DataOnlyRunner();
  runner.graph.push_back(TestRule("//dcfs:other_reader_test",
                                  {"//dcfs:other_reader_test.cc"},
                                  {"//dcfs:testdata/case.txt"}));
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_test                FAILED in 1s\n"
           "//dcfs:other_reader_test       PASSED in 1s\n");
  runner.test_results[kLastSha] =
      Exit(0,
           "//dcfs:baz_test                PASSED in 1s\n"
           "//dcfs:foo_test                PASSED in 1s\n"
           "//dcfs:other_reader_test       PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(BazelTests(runner),
              ElementsAre(TestLine("//dcfs:foo_test //dcfs:other_reader_test"),
                          TestLine("//dcfs:baz_test //dcfs:foo_test "
                                   "//dcfs:other_reader_test")));
}

TEST(CheckTest, ARefusalAtTheFirstCommitRunsNothingAtTheLast) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] = Exit(0, "//dcfs:foo_test PASSED in 9s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(BazelTests(runner), SizeIs(1));
  EXPECT_THAT(
      runner.Checkouts(),
      Not(Contains(absl::StrCat("git checkout -q --detach ", kLastSha))));
  EXPECT_EQ(report.at_last.outcome, Outcome::kNotRun);
  EXPECT_THAT(FormatReport(report), Not(HasSubstr("at last")));
}

// A commit with a `No-behaviour-change:` trailer (Options::green_only): FIRST
// is its parent and LAST the commit. It changes the test file dcfs/foo_test.cc,
// which bar_test also reads, and the code dcfs/foo.cc, which baz_test reads;
// qux_test reads neither. Nothing is scripted for the parent: a Bazel call or a
// checkout there is an error.
ScriptedRunner GreenRunner() {
  ScriptedRunner r;
  r.answers["git status --porcelain"] = Exit(0, "");
  r.answers["git rev-parse --abbrev-ref HEAD"] = Exit(0, "step-x\n");
  r.answers["git rev-parse --verify FIRST^{commit}"] = Exit(0, kFirstSha);
  r.answers["git rev-parse --verify LAST^{commit}"] = Exit(0, kLastSha);
  r.answers[std::string("git merge-base --is-ancestor ") + kFirstSha + " " +
            kLastSha] = Exit(0, "");
  r.answers[std::string("git diff-tree --no-commit-id --name-status -r "
                        "--no-renames --root ") +
            kLastSha] = Exit(0, "M\tdcfs/foo_test.cc\nM\tdcfs/foo.cc\n");
  r.answers[absl::StrCat("git diff --name-status --no-renames ", kFirstSha, " ",
                         kLastSha)] =
      Exit(0, "M\tdcfs/foo.cc\nM\tdcfs/foo_test.cc\n");
  r.answers[absl::StrCat("git cat-file -e ", kLastSha,
                         ":dcfs/testdata/BUILD.bazel")] = Exit(kGitFatal, "");
  r.answers[absl::StrCat("git cat-file -e ", kLastSha, ":dcfs/BUILD.bazel")] =
      Exit(0, "");
  r.graph = {
      TestRule("//dcfs:foo_test", {"//dcfs:foo_test.cc"}),
      TestRule("//dcfs:bar_test", {"//dcfs:bar_test.cc"},
               {"//dcfs:foo_test.cc"}),
      TestRule("//dcfs:baz_test", {"//dcfs:baz_test.cc"}, {"//dcfs:foo.cc"}),
      TestRule("//dcfs:qux_test", {"//dcfs:qux_test.cc"})};
  r.test_results[kLastSha] =
      Exit(0,
           "//dcfs:bar_test                PASSED in 1s\n"
           "//dcfs:baz_test                PASSED in 1s\n"
           "//dcfs:foo_test                PASSED in 1s\n");
  return r;
}

Options GreenOptions(const ScriptedRunner &runner) {
  Options options = OptionsOf(runner);
  options.green_only = true;
  return options;
}

Options FixesOptions(const ScriptedRunner &runner,
                     std::vector<std::string> names) {
  Options options = GreenOptions(runner);
  options.fixes_test = std::move(names);
  return options;
}

TEST(CheckTest, AFixesTestCommitRunsExactlyTheNamedTestsAtTheParent) {
  // baz_test reads dcfs/foo.cc, which the commit changes: it fails before the
  // fix and is the only test the red stage runs. Green runs the readers and it,
  // once.
  ScriptedRunner runner = GreenRunner();
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:baz_test                FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(
      Report report, Check(runner, FixesOptions(runner, {"//dcfs:baz_test"})));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.at_first.failed, ElementsAre("//dcfs:baz_test"));
  EXPECT_THAT(
      BazelTests(runner),
      ElementsAre(TestLine("//dcfs:baz_test"),
                  TestLine("//dcfs:bar_test //dcfs:baz_test //dcfs:foo_test")));
  // The checkout the green set is read at, the parent, the commit again.
  EXPECT_THAT(runner.Checkouts(),
              ElementsAre(std::string("git checkout -q --detach ") + kLastSha,
                          std::string("git checkout -q --detach ") + kFirstSha,
                          std::string("git checkout -q --detach ") + kLastSha,
                          "git checkout -q step-x"));
}

TEST(CheckTest, AFixesTestThatPassesAtTheParentIsRefusedWithNoGreenRun) {
  ScriptedRunner runner = GreenRunner();
  runner.test_results[kFirstSha] =
      Exit(0, "//dcfs:baz_test                PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(
      Report report, Check(runner, FixesOptions(runner, {"//dcfs:baz_test"})));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, Contains(AllOf(HasSubstr("//dcfs:baz_test"),
                                             HasSubstr("must fail"))));
  EXPECT_THAT(BazelTests(runner), SizeIs(1));
}

TEST(CheckTest, AFixesTestThatDidNotRunAtTheParentIsRefused) {
  // Another test failed; baz_test has no verdict.
  ScriptedRunner runner = GreenRunner();
  runner.graph.push_back(
      TestRule("//dcfs:code_test", {"//dcfs:code_test.cc"}, {"//dcfs:foo.cc"}));
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:code_test               FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(
      Report report, Check(runner, FixesOptions(runner, {"//dcfs:baz_test",
                                                         "//dcfs:code_test"})));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, ElementsAre(AllOf(HasSubstr("//dcfs:baz_test"),
                                                HasSubstr("did not fail"))));
  EXPECT_THAT(BazelTests(runner),
              ElementsAre(TestLine("//dcfs:baz_test //dcfs:code_test")));
}

TEST(CheckTest, AFixesTestThatNamesNoTestIsRefusedBeforeAnyBazelRun) {
  ScriptedRunner runner = GreenRunner();
  ASSERT_OK_AND_ASSIGN(
      Report report, Check(runner, FixesOptions(runner, {"//dcfs:nope_test"})));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, ElementsAre(AllOf(HasSubstr("//dcfs:nope_test"),
                                                HasSubstr("names no test"))));
  EXPECT_THAT(BazelTests(runner), IsEmpty());
  EXPECT_THAT(runner.Checkouts(), ElementsAre("git checkout -q step-x"));
}

TEST(CheckTest, AFixesTestThatReadsNothingTheCommitChangesIsRefused) {
  // qux_test is red on main for a reason of its own: it gets no credit for a
  // change it does not read.
  ScriptedRunner runner = GreenRunner();
  ASSERT_OK_AND_ASSIGN(
      Report report, Check(runner, FixesOptions(runner, {"//dcfs:qux_test"})));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(AllOf(HasSubstr("//dcfs:qux_test"),
                                HasSubstr("reads none of the files the "
                                          "commit changes"))));
  EXPECT_THAT(BazelTests(runner), IsEmpty());
}

TEST(CheckTest, AFixesTestThatIsTheCommitsOwnTestIsRefused) {
  // The commit changes foo_test.cc, foo_test's own source: it may edit the
  // test to make it pass, and its own cases need to fail first, not be named.
  ScriptedRunner runner = GreenRunner();
  ASSERT_OK_AND_ASSIGN(
      Report report, Check(runner, FixesOptions(runner, {"//dcfs:foo_test"})));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(AllOf(HasSubstr("//dcfs:foo_test"),
                                HasSubstr("it is the commit's own test; it "
                                          "needs no Fixes-test"))));
  EXPECT_THAT(BazelTests(runner), IsEmpty());
}

TEST(CheckTest, AFixesTestThatFailsAtTheCommitIsRefused) {
  ScriptedRunner runner = GreenRunner();
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:baz_test                FAILED in 1s\n");
  runner.test_results[kLastSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:bar_test                PASSED in 1s\n"
           "//dcfs:baz_test                FAILED in 1s\n"
           "//dcfs:foo_test                PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(
      Report report, Check(runner, FixesOptions(runner, {"//dcfs:baz_test"})));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(AllOf(HasSubstr("//dcfs:baz_test"),
                             HasSubstr("did not pass at the last commit"))));
}

TEST(CheckTest, FixesTestWithoutGreenOnlyIsNoVerdict) {
  ScriptedRunner runner = GreenRunner();
  Options options = OptionsOf(runner);
  options.fixes_test = {"//dcfs:qux_test"};
  EXPECT_THAT(Check(runner, options),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(CheckTest, AGreenOnlyCommitMakesNoBazelCallAtTheParent) {
  ScriptedRunner runner = GreenRunner();
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, GreenOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_EQ(report.at_first.outcome, Outcome::kNotRun);
  EXPECT_THAT(runner.Checkouts(),
              ElementsAre(std::string("git checkout -q --detach ") + kLastSha,
                          "git checkout -q step-x"));
  EXPECT_THAT(FormatReport(report), Not(HasSubstr("at first")));
}

TEST(CheckTest, AGreenOnlyCommitRunsTheReadersAndTheDependentsOnce) {
  ScriptedRunner runner = GreenRunner();
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, GreenOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:bar_test", "//dcfs:baz_test",
                                          "//dcfs:foo_test"));
  EXPECT_THAT(
      BazelTests(runner),
      ElementsAre(TestLine("//dcfs:bar_test //dcfs:baz_test //dcfs:foo_test")));
}

TEST(CheckTest, AGreenOnlyCommitWhoseTestFailsIsRefused) {
  ScriptedRunner runner = GreenRunner();
  runner.test_results[kLastSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:baz_test                FAILED in 1s\n"
           "//dcfs:foo_test                PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, GreenOptions(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.at_last.failed, ElementsAre("//dcfs:baz_test"));
  EXPECT_THAT(report.reasons, Contains(HasSubstr("fail at the last")));
  EXPECT_EQ(runner.Checkouts().back(), "git checkout -q step-x");
}

// The `git grep` that reads every Starlark load.
constexpr char kGrepLoads[] = "git grep -n -A1 -e load( -- *.bzl *BUILD.bazel";

// The commit changes only `files` (name-status lines), whose package files the
// runner answers for: dcfs and tools have a BUILD file, and the root has none
// unless `root_package`.
void ScriptGreenChange(ScriptedRunner &r, std::string_view files,
                       bool root_package = true) {
  r.answers[absl::StrCat(
      "git diff-tree --no-commit-id --name-status -r --no-renames --root ",
      kLastSha)] = Exit(0, std::string(files));
  r.answers[absl::StrCat("git diff --name-status --no-renames ", kFirstSha, " ",
                         kLastSha)] = Exit(0, std::string(files));
  r.answers[absl::StrCat("git cat-file -e ", kLastSha, ":tools/BUILD.bazel")] =
      Exit(0, "");
  r.answers[absl::StrCat("git cat-file -e ", kLastSha, ":BUILD.bazel")] =
      Exit(root_package ? 0 : kGitFatal, "");
}

TEST(CheckTest, AGreenOnlyCommitThatChangesABuildFileRunsTheTestsOfItsPackage) {
  // dcfs/BUILD.bazel changes: foo_test is in the package, and far_test reaches
  // //dcfs:lib, a rule of it; qux_test is neither.
  ScriptedRunner runner = GreenRunner();
  ScriptGreenChange(runner, "M\tdcfs/BUILD.bazel\n");
  runner.graph = {
      TestRule("//dcfs:foo_test", {"//dcfs:foo_test.cc"}),
      TestRule("//dcfs:lib", {"//dcfs:lib.cc"}),
      TestRule("//far:far_test", {"//far:far_test.cc"}, {"//dcfs:lib"}),
      TestRule("//other:qux_test", {"//other:qux_test.cc"})};
  runner.graph[1].is_test = false;
  runner.test_results[kLastSha] = Exit(0, "//dcfs:foo_test PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, GreenOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(BazelTests(runner),
              ElementsAre(TestLine("//dcfs:foo_test //far:far_test")));
}

TEST(CheckTest, AGreenOnlyCommitThatChangesAMacroRunsTheTestsOfItsLoaders) {
  // tools/macro.bzl is no test file; dcfs/BUILD.bazel loads it.
  ScriptedRunner runner = GreenRunner();
  ScriptGreenChange(runner, "M\ttools/macro.bzl\n");
  runner.answers[kGrepLoads] =
      Exit(0, "dcfs/BUILD.bazel:3:load(\"//tools:macro.bzl\", \"m\")\n");
  runner.graph = {TestRule("//dcfs:foo_test", {"//dcfs:foo_test.cc"}),
                  TestRule("//other:qux_test", {"//other:qux_test.cc"})};
  runner.test_results[kLastSha] = Exit(0, "//dcfs:foo_test PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, GreenOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(BazelTests(runner), ElementsAre(TestLine("//dcfs:foo_test")));
}

// The line that runs every test but the one the history gate's tree checks
// leave out (tools/history_gate.sh, TREE_CHECKS).
std::string EveryTestLine() {
  return TestLine("-- //... -//tools/embeddings:requirements.test");
}

TEST(CheckTest, AGreenOnlyCommitThatDeletesABuildFileRunsTheParentPackage) {
  // dcfs/sub/BUILD.bazel is deleted: its files move into package dcfs.
  ScriptedRunner runner = GreenRunner();
  ScriptGreenChange(runner, "D\tdcfs/sub/BUILD.bazel\n");
  runner.answers[absl::StrCat("git cat-file -e ", kFirstSha,
                              ":dcfs/sub/BUILD.bazel")] = Exit(0, "");
  runner.answers[absl::StrCat("git cat-file -e ", kLastSha,
                              ":dcfs/sub/BUILD.bazel")] = Exit(kGitFatal, "");
  runner.graph = {TestRule("//dcfs:foo_test", {"//dcfs:foo_test.cc"}),
                  TestRule("//other:qux_test", {"//other:qux_test.cc"})};
  runner.test_results[kLastSha] = Exit(0, "//dcfs:foo_test PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, GreenOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(BazelTests(runner), ElementsAre(TestLine("//dcfs:foo_test")));
}

TEST(CheckTest, AGreenOnlyCommitThatDeletesTheLastBuildFileRunsEveryTest) {
  // Nothing above dcfs/sub has a BUILD file: its files are in no package.
  ScriptedRunner runner = GreenRunner();
  ScriptGreenChange(runner, "D\tdcfs/sub/BUILD.bazel\n",
                    /*root_package=*/false);
  runner.answers[absl::StrCat("git cat-file -e ", kFirstSha,
                              ":dcfs/sub/BUILD.bazel")] = Exit(0, "");
  runner.answers[absl::StrCat("git cat-file -e ", kLastSha,
                              ":dcfs/sub/BUILD.bazel")] = Exit(kGitFatal, "");
  runner.answers[absl::StrCat("git cat-file -e ", kLastSha,
                              ":dcfs/BUILD.bazel")] = Exit(kGitFatal, "");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, GreenOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(BazelTests(runner), ElementsAre(EveryTestLine()));
}

TEST(CheckTest,
     AGreenOnlyCommitThatChangesAMacroNoBuildFileLoadsRunsEveryTest) {
  // A module extension: only MODULE.bazel uses it, so no package loads it.
  ScriptedRunner runner = GreenRunner();
  ScriptGreenChange(runner, "M\ttools/extension.bzl\n");
  runner.answers[kGrepLoads] = Exit(1, "");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, GreenOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(BazelTests(runner), ElementsAre(EveryTestLine()));
}

TEST(CheckTest, AGreenOnlyCommitThatChangesAGlobalBuildInputRunsEveryTest) {
  ScriptedRunner runner = GreenRunner();
  ScriptGreenChange(runner, "M\tMODULE.bazel\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, GreenOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(BazelTests(runner), ElementsAre(EveryTestLine()));
}

TEST(CheckTest, AFixesTestRunsEvenWhenEveryTestRuns) {
  // MODULE.bazel changes, so //... runs; `//...` leaves out a manual test, so
  // the named one is appended and must pass.
  ScriptedRunner runner = GreenRunner();
  ScriptGreenChange(runner, "M\tMODULE.bazel\n");
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:qux_test                FAILED in 1s\n");
  runner.test_results[kLastSha] =
      Exit(0, "//dcfs:qux_test                PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(
      Report report, Check(runner, FixesOptions(runner, {"//dcfs:qux_test"})));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(BazelTests(runner),
              ElementsAre(TestLine("//dcfs:qux_test"),
                          TestLine("-- //... "
                                   "-//tools/embeddings:requirements.test "
                                   "//dcfs:qux_test")));
}

TEST(CheckTest, AFixesTestIsCheckedAgainstTheCodeBesideAGlobalInput) {
  // .bazelrc changes and so does dcfs/foo.cc: //... runs, but a named test
  // must still read the code, or any red test could ride on the config.
  ScriptedRunner runner = GreenRunner();
  ScriptGreenChange(runner, "M\t.bazelrc\nM\tdcfs/foo.cc\n");
  ASSERT_OK_AND_ASSIGN(
      Report report, Check(runner, FixesOptions(runner, {"//dcfs:qux_test"})));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(AllOf(HasSubstr("//dcfs:qux_test"),
                                HasSubstr("reads none of the files the "
                                          "commit changes"))));
  EXPECT_THAT(BazelTests(runner), IsEmpty());
}

TEST(CheckTest, AFixesTestIsCheckedAgainstALoadedMacroBesideAGlobalInput) {
  // MODULE.bazel and a .bzl file dcfs/BUILD.bazel loads change: the macro's
  // loaders are known, so the named test must be among theirs. other_test is
  // red on main for its own reasons and in no loading package.
  ScriptedRunner runner = GreenRunner();
  ScriptGreenChange(runner, "M\tMODULE.bazel\nM\ttools/macro.bzl\n");
  runner.answers[kGrepLoads] =
      Exit(0, "dcfs/BUILD.bazel:3:load(\"//tools:macro.bzl\", \"m\")\n");
  runner.graph.back() =
      TestRule("//other:other_test", {"//other:other_test.cc"});
  ASSERT_OK_AND_ASSIGN(
      Report report,
      Check(runner, FixesOptions(runner, {"//other:other_test"})));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(AllOf(HasSubstr("//other:other_test"),
                                HasSubstr("reads none of the files the "
                                          "commit changes"))));
  EXPECT_THAT(BazelTests(runner), IsEmpty());
}

TEST(CheckTest, AFixesTestWhoseDataTheCommitEditsIsTheCommitsOwnTest) {
  // baz_test lists dcfs/testdata/case.txt, which the commit edits: it could be
  // made to pass by its golden file. TestsWithSource matches srcs only.
  ScriptedRunner runner = GreenRunner();
  ScriptGreenChange(runner, "M\tdcfs/testdata/case.txt\nM\tdcfs/foo.cc\n");
  runner.graph[2] = TestRule("//dcfs:baz_test", {"//dcfs:baz_test.cc"},
                             {"//dcfs:foo.cc", "//dcfs:testdata/case.txt"});
  ASSERT_OK_AND_ASSIGN(
      Report report, Check(runner, FixesOptions(runner, {"//dcfs:baz_test"})));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(AllOf(HasSubstr("//dcfs:baz_test"),
                                HasSubstr("it is the commit's own test; it "
                                          "needs no Fixes-test"))));
  EXPECT_THAT(BazelTests(runner), IsEmpty());
}

TEST(CheckTest, AGreenOnlyCommitThatChangesAFileInNoPackageRunsEveryTest) {
  ScriptedRunner runner = GreenRunner();
  ScriptGreenChange(runner, "M\tNOTES\n", /*root_package=*/false);
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, GreenOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(BazelTests(runner), ElementsAre(EveryTestLine()));
}

TEST(CheckTest, AGreenOnlyCommitWhoseEveryTestRunFailsIsRefused) {
  ScriptedRunner runner = GreenRunner();
  ScriptGreenChange(runner, "M\t.bazelrc\n");
  runner.test_results[kLastSha] =
      Exit(kBazelTestsFailed, "//dcfs:baz_test FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, GreenOptions(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, Contains(HasSubstr("fail at the last")));
}

TEST(CheckTest, AGreenOnlyCommitWithNoReaderRunsNoBazel) {
  ScriptedRunner runner = GreenRunner();
  runner.graph = {TestRule("//dcfs:qux_test", {"//dcfs:qux_test.cc"})};
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, GreenOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(BazelTests(runner), IsEmpty());
}

TEST(CheckTest, AGreenOnlyCommitFindsTheDependentsInTheCommitsOwnGraph) {
  // new_test reads dcfs/foo.cc and exists only at the commit.
  ScriptedRunner runner = GreenRunner();
  runner.last_graph = runner.graph;
  runner.last_graph.push_back(
      TestRule("//dcfs:new_test", {"//dcfs:new_test.cc"}, {"//dcfs:foo.cc"}));
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, GreenOptions(runner)));
  EXPECT_THAT(report.targets, Contains("//dcfs:new_test"));
}

TEST(CheckTest, RejectsTestsThatStillFailAtTheLastCommit) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kLastSha] =
      Exit(kBazelTestsFailed, "[  FAILED  ] FooTest.Works (0 ms)\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_EQ(report.at_last.outcome, Outcome::kTestsFailed);
  EXPECT_THAT(report.at_last.failing, ElementsAre("FooTest.Works"));
  EXPECT_THAT(report.reasons, ElementsAre(HasSubstr("fail at the last")));
}

TEST(CheckTest, ABuildFailureAtTheFirstCommitCountsAsFailingAndIsLabelled) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] =
      Exit(1, "ERROR: dcfs/foo_test.cc: no member 'Bar'\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted());
  EXPECT_EQ(report.at_first.outcome, Outcome::kBuildFailed);
  EXPECT_THAT(FormatReport(report), HasSubstr("build failed"));
}

// Two tests read the slice's test file; the first commit's outcome of the
// second is the case.
ScriptedRunner TwoOwnersRunner() {
  ScriptedRunner r = HappyRunner();
  r.graph = {TestRule("//dcfs:foo_test", {"//dcfs:foo_test.cc"}),
             TestRule("//dcfs:foo_b_test", {"//dcfs:foo_test.cc"})};
  r.test_results[kLastSha] =
      Exit(0,
           "//dcfs:foo_test                PASSED in 1s\n"
           "//dcfs:foo_b_test              PASSED in 1s\n");
  return r;
}

TEST(CheckTest, AnOwnerThatTimedOutIsRefusedWhileAnotherOwnerFailed) {
  ScriptedRunner runner = TwoOwnersRunner();
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_test                FAILED in 1s\n"
           "//dcfs:foo_b_test              TIMEOUT in 60.0s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("//dcfs:foo_b_test did not fail at the "
                                    "first commit")));
}

TEST(CheckTest, AnOwnerWithNoStatusIsRefusedWhileAnotherOwnerFailed) {
  ScriptedRunner runner = TwoOwnersRunner();
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_test                FAILED in 1s\n"
           "//dcfs:foo_b_test              NO STATUS\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("//dcfs:foo_b_test did not fail at the "
                                    "first commit")));
}

TEST(CheckTest, OwnersThatAllFailedAreAccepted) {
  ScriptedRunner runner = TwoOwnersRunner();
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_test                FAILED in 1s\n"
           "//dcfs:foo_b_test              FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
}

// The two owners compile dcfs/foo_test.cc; //dcfs:foo_b_test selects other
// cases of it (as the dir_cache_fs_*_test variants select by --gtest_filter).
// The first commit adds the case FooTest.New to the file, which has FooTest.Old
// before it; the main target fails at the first commit, the variant passes.
constexpr char kCaseSource[] =
    "TEST(FooTest, Old) {\n"
    "  EXPECT_TRUE(true);\n"
    "}\n"
    "\n"
    "TEST(FooTest, New) {\n"
    "  EXPECT_TRUE(false);\n"
    "}\n";

constexpr char kVariantXml[] =
    "/out/k8-fastbuild/testlogs/dcfs/foo_b_test/test.xml";

// The XML of a variant that ran `ran`, as Bazel keeps a binary's log in it;
// `prefix` is what the log has before the bracket of the RUN line.
std::string CaseXml(std::string_view ran, std::string_view prefix = "?[0;32m") {
  return absl::StrCat(
      "<testsuites><testsuite name=\"dcfs/foo_b_test\"><testcase "
      "name=\"dcfs/foo_b_test\" status=\"run\"></testcase><system-out>\n"
      "Note: Google Test filter = x\n",
      prefix, "[ RUN      ] ?[m", ran,
      "\n</system-out></testsuite></testsuites>\n");
}

ScriptedRunner CaseVariantRunner(std::string_view hunk,
                                 std::string_view failed_case,
                                 std::string_view variant_ran,
                                 std::string_view source = kCaseSource,
                                 std::string_view file = "dcfs/foo_test.cc") {
  ScriptedRunner r = TwoOwnersRunner();
  std::string source_label =
      absl::StrCat("//dcfs:", file.substr(file.rfind('/') + 1));
  r.graph = {TestRule("//dcfs:foo_test", {source_label}),
             TestRule("//dcfs:foo_b_test", {source_label})};
  r
      .answers[absl::StrCat("git diff-tree --no-commit-id --name-status -r "
                            "--no-renames --root ",
                            kFirstSha)] =
      Exit(0, absl::StrCat("A\t", file, "\nM\tdcfs/BUILD.bazel\n"));
  r.test_results[kFirstSha] = Exit(
      kBazelTestsFailed,
      absl::StrCat("//dcfs:foo_test                FAILED in 1s\n", failed_case,
                   "\n"
                   "//dcfs:foo_b_test              PASSED in 1s\n"));
  r
      .answers[absl::StrCat("git diff-tree -p -U0 --no-commit-id --no-renames "
                            "--root ",
                            kFirstSha, " -- ", file)] =
      Exit(0, absl::StrCat("diff --git a/", file, " b/", file, "\n", hunk));
  r.answers[absl::StrCat("git show ", kFirstSha, ":", file)] =
      Exit(0, std::string(source));
  // A stale file of an earlier run, which the run must not leave in place.
  r.answers["bazel info bazel-testlogs"] =
      Exit(0, "/out/k8-fastbuild/testlogs\n");
  // The workspace's link points elsewhere, at a file the run did not write.
  r.files["/ws/bazel-testlogs/dcfs/foo_b_test/test.xml"] =
      CaseXml("FooTest.Stale");
  r.files[kVariantXml] = CaseXml("FooTest.Stale");
  r.written_by_test[kVariantXml] = CaseXml(variant_ran);
  return r;
}

std::string Failed(std::string_view name) {
  return absl::StrCat("[  FAILED  ] ", name, " (0 ms)");
}

constexpr char kNewCaseHunk[] =
    "@@ -3,0 +4,4 @@\n+\n+TEST(FooTest, New) {\n+  EXPECT_TRUE(false);\n+}\n";

// The reason of a variant refused for having passed.
Matcher<std::string> PassedVariant() {
  return HasSubstr(
      "//dcfs:foo_b_test passed at the first commit, though its "
      "own source");
}

TEST(CheckTest, AVariantThatRunsNoChangedCaseMayPassWhileTheMainTargetFails) {
  ScriptedRunner runner =
      CaseVariantRunner(kNewCaseHunk, Failed("FooTest.New"), "FooTest.Old");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
}

TEST(CheckTest, TheTestXmlOfAnEarlierRunIsRemovedBeforeTheRun) {
  ScriptedRunner runner =
      CaseVariantRunner(kNewCaseHunk, Failed("FooTest.New"), "FooTest.Old");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  std::string removal = absl::StrCat("rm -f ", kVariantXml);
  auto first_run = absl::c_find_if(runner.calls, [](const std::string &c) {
    return c.starts_with("bazel test ");
  });
  auto removed = absl::c_find(runner.calls, removal);
  ASSERT_NE(removed, runner.calls.end());
  EXPECT_LT(removed, first_run);
}

TEST(CheckTest, AStaleTestXmlIsNotUsedWhenTheRunWroteNone) {
  // The run's cached result wrote no test.xml: the stale one it replaced said
  // the variant ran only FooTest.Stale, which would clear it.
  ScriptedRunner runner =
      CaseVariantRunner(kNewCaseHunk, Failed("FooTest.New"), "FooTest.Old");
  runner.written_by_test.clear();
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons, ElementsAre(PassedVariant()));
}

TEST(CheckTest, TheTestLogsAreThoseBazelInfoNamesNotTheWorkspaceLink) {
  // The stale file under the link says the variant ran only FooTest.Stale.
  ScriptedRunner runner =
      CaseVariantRunner(kNewCaseHunk, Failed("FooTest.New"), "FooTest.New");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              ElementsAre(AllOf(PassedVariant(), HasSubstr("FooTest.New"))));
}

TEST(CheckTest, TheGateAndBazelNoticesAroundTheInfoPathAreNotThePath) {
  // The runner gives stdout and stderr together: Bazel's progress and
  // warnings come with the path, as in the gate's real output.
  ScriptedRunner runner =
      CaseVariantRunner(kNewCaseHunk, Failed("FooTest.New"), "FooTest.Old");
  runner.answers["bazel info bazel-testlogs"] =
      Exit(0,
           "Loading: 0 packages loaded\n"
           "WARNING: For repository 'platforms', the root module requires "
           "module version platforms@1.0.0\n"
           "/out/k8-fastbuild/testlogs\n"
           "INFO: a notice after it\n"
           "/home/russ/.cache/bazel/install_base\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
}

TEST(CheckTest, ARefusalSaysWhyTheCasesWereUnknown) {
  ScriptedRunner runner =
      CaseVariantRunner(kNewCaseHunk, Failed("FooTest.New"), "FooTest.Old");
  runner.written_by_test.clear();
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(
      report.reasons,
      ElementsAre(AllOf(
          PassedVariant(), HasSubstr("cases unknown"),
          HasSubstr(
              "no test.xml for //dcfs:foo_b_test "
              "at /out/k8-fastbuild/testlogs/dcfs/foo_b_test/test.xml"))));
  runner =
      CaseVariantRunner(kNewCaseHunk, Failed("FooTest.New"), "FooTest.Old");
  runner.answers["bazel info bazel-testlogs"] = Exit(1, "no server");
  ASSERT_OK_AND_ASSIGN(report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("`bazel info bazel-testlogs` failed")));
  runner = CaseVariantRunner("@@ -4,0 +4 @@\n+int helper;\n",
                             Failed("FooTest.New"), "FooTest.Old");
  ASSERT_OK_AND_ASSIGN(report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("no changed case found in the test "
                                    "sources of the slice")));
}

// The reason a variant's refusal gives for the cases it could not know.
Matcher<std::string> Unknown(std::string_view why) {
  return AllOf(PassedVariant(), HasSubstr("cases unknown: "),
               HasSubstr(std::string(why)));
}

TEST(CheckTest, EachReasonTheCasesAreUnknownIsSaid) {
  std::string diff =
      absl::StrCat("git diff-tree -p -U0 --no-commit-id --no-renames --root ",
                   kFirstSha, " -- dcfs/foo_test.cc");
  std::string show = absl::StrCat("git show ", kFirstSha, ":dcfs/foo_test.cc");
  auto variant = [] {
    return CaseVariantRunner(kNewCaseHunk, Failed("FooTest.New"),
                             "FooTest.Old");
  };
  auto reasons = [](ScriptedRunner &runner) {
    absl::StatusOr<Report> report = Check(runner, OptionsOf(runner));
    EXPECT_THAT(report, IsOk());
    return report.ok() ? report->reasons : std::vector<std::string>();
  };
  ScriptedRunner runner = variant();
  runner.answers[diff] = Exit(1, "failed");
  EXPECT_THAT(reasons(runner),
              ElementsAre(Unknown("git diff-tree of dcfs/foo_test.cc failed")));
  runner = variant();
  runner.answers[show] = Exit(1, "failed");
  EXPECT_THAT(reasons(runner),
              ElementsAre(Unknown("git show of dcfs/foo_test.cc failed")));
  runner = variant();
  runner.failing_removals.insert(absl::StrCat("rm -f ", kVariantXml));
  EXPECT_THAT(
      reasons(runner),
      ElementsAre(Unknown("cannot remove the test.xml of //dcfs:foo_b_test")));
  runner = variant();
  runner.written_by_test.clear();
  EXPECT_THAT(reasons(runner),
              ElementsAre(Unknown(
                  "no test.xml for //dcfs:foo_b_test at "
                  "/out/k8-fastbuild/testlogs/dcfs/foo_b_test/test.xml")));
  runner = variant();
  runner.written_by_test[kVariantXml] =
      "<testsuites><testcase name=\"dcfs/foo_b_test\"/></testsuites>\n";
  EXPECT_THAT(reasons(runner), ElementsAre(Unknown("names no case")));
  runner = variant();
  runner.test_results[kFirstSha] =
      Exit(1,
           "ERROR: dcfs/foo_test.cc: no member 'Bar'\n"
           "//dcfs:foo_b_test              PASSED in 1s\n");
  EXPECT_THAT(reasons(runner),
              Contains(Unknown("the first run ended in a build failure")));
}

TEST(CheckTest, ABazelInfoThatFailsMakesTheCasesUnknown) {
  ScriptedRunner runner =
      CaseVariantRunner(kNewCaseHunk, Failed("FooTest.New"), "FooTest.Old");
  runner.answers["bazel info bazel-testlogs"] = Exit(1, "no server");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons, ElementsAre(PassedVariant()));
}

TEST(CheckTest, ATestXmlThatCannotBeRemovedMakesTheCasesUnknown) {
  ScriptedRunner runner =
      CaseVariantRunner(kNewCaseHunk, Failed("FooTest.New"), "FooTest.Old");
  runner.failing_removals.insert(absl::StrCat("rm -f ", kVariantXml));
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons, ElementsAre(PassedVariant()));
}

TEST(CheckTest, AVariantThatRunsAChangedCaseAndPassesIsRefused) {
  ScriptedRunner runner =
      CaseVariantRunner(kNewCaseHunk, Failed("FooTest.New"), "FooTest.New");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              ElementsAre(AllOf(PassedVariant(), HasSubstr("FooTest.New"))));
}

TEST(CheckTest, AChangedCaseThatFailsInNoTargetIsRefused) {
  ScriptedRunner runner =
      CaseVariantRunner(kNewCaseHunk, Failed("FooTest.Old"), "FooTest.Old");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons, ElementsAre(AllOf(HasSubstr("FooTest.New"),
                                                HasSubstr("did not fail"))));
}

TEST(CheckTest, AChangedBodyChangesItsCaseAndNoOther) {
  // Line 6 of the source is inside FooTest.New's body: FooTest.Old, which the
  // variant runs and passes, is not changed.
  ScriptedRunner runner = CaseVariantRunner(
      "@@ -6 +6 @@\n-  EXPECT_TRUE(true);\n"
      "+  EXPECT_TRUE(false);\n",
      Failed("FooTest.New"), "FooTest.Old");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  // Line 2 is inside FooTest.Old's: the variant that runs it and passes is
  // refused.
  runner = CaseVariantRunner(
      "@@ -2 +2 @@\n-  EXPECT_TRUE(false);\n"
      "+  EXPECT_TRUE(true);\n",
      Failed("FooTest.Old"), "FooTest.Old");
  ASSERT_OK_AND_ASSIGN(report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons, ElementsAre(PassedVariant()));
}

TEST(CheckTest, ADiffThatOnlyDeletesACaseHeaderChangesNoCase) {
  // The hunk removes a header: no case that stays changed, so the strict rule
  // stands (no changed case to judge by).
  ScriptedRunner runner =
      CaseVariantRunner("@@ -5 +4,0 @@\n-TEST(FooTest, Gone) {\n",
                        Failed("FooTest.New"), "FooTest.Old");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons, ElementsAre(PassedVariant()));
}

TEST(CheckTest, ASliceThatChangesNoCaseKeepsTheStrictRule) {
  // Line 4 is between the cases (a helper's, say).
  ScriptedRunner runner = CaseVariantRunner(
      "@@ -4,0 +4 @@\n+int helper;\n", Failed("FooTest.New"), "FooTest.Old");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons, ElementsAre(PassedVariant()));
}

TEST(CheckTest, AFailingDiffOrShowMakesTheCasesUnknown) {
  std::string diff =
      absl::StrCat("git diff-tree -p -U0 --no-commit-id --no-renames --root ",
                   kFirstSha, " -- dcfs/foo_test.cc");
  std::string show = absl::StrCat("git show ", kFirstSha, ":dcfs/foo_test.cc");
  for (const std::string &line : {diff, show}) {
    ScriptedRunner runner =
        CaseVariantRunner(kNewCaseHunk, Failed("FooTest.New"), "FooTest.Old");
    runner.answers[line] = Exit(1, "failed");
    ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
    EXPECT_THAT(report.reasons, ElementsAre(PassedVariant())) << line;
    runner.answers.erase(line);
    ASSERT_OK_AND_ASSIGN(report, Check(runner, OptionsOf(runner)));
    EXPECT_THAT(report.reasons, ElementsAre(PassedVariant())) << line;
  }
}

TEST(CheckTest, APassingTargetIsRefusedWhenTheCasesAreUnknown) {
  ScriptedRunner runner =
      CaseVariantRunner(kNewCaseHunk, Failed("FooTest.New"), "FooTest.Old");
  // The run wrote no test.xml: the cases it ran are unknown.
  runner.written_by_test.clear();
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons, ElementsAre(PassedVariant()));
  // A test.xml that names no case, as Bazel writes for a binary of no test
  // framework, is as unknown.
  runner =
      CaseVariantRunner(kNewCaseHunk, Failed("FooTest.New"), "FooTest.Old");
  runner.written_by_test[kVariantXml] =
      "<testsuites><testsuite><testcase name=\"dcfs/foo_b_test\"/>"
      "</testsuite></testsuites>\n";
  ASSERT_OK_AND_ASSIGN(report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons, ElementsAre(PassedVariant()));
}

TEST(CheckTest, TheNamesAVariantRanAreReadAsTheSourceNamesThem) {
  // Value-parameterised, typed, and a log with an ESC before the bracket.
  for (std::string ran : {"Inst/FooTest.New/0", "FooTest/0.New"}) {
    ScriptedRunner runner =
        CaseVariantRunner(kNewCaseHunk, Failed("FooTest.New"), ran);
    ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
    EXPECT_THAT(report.reasons,
                ElementsAre(AllOf(PassedVariant(), HasSubstr("FooTest.New"))))
        << ran;
  }
  ScriptedRunner runner =
      CaseVariantRunner(kNewCaseHunk, Failed("FooTest.New"), "FooTest.New");
  runner.written_by_test[kVariantXml] = CaseXml("FooTest.New", "\x1b[0;32m");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons, ElementsAre(PassedVariant()));
}

TEST(CheckTest, AWrappedHeaderMapsALineOfItsNameToTheCase) {
  constexpr char kWrapped[] =
      "TEST(FooTest, Old) {\n"
      "}\n"
      "TEST(FooTest,\n"
      "     NewWithALongName) {\n"
      "}\n";
  // The hunk changes only line 4, the second line of the header.
  ScriptedRunner runner = CaseVariantRunner(
      "@@ -4 +4 @@\n-     NewName) {\n+     NewWithALongName) {\n",
      Failed("FooTest.NewWithALongName"), "FooTest.NewWithALongName", kWrapped);
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              ElementsAre(AllOf(PassedVariant(),
                                HasSubstr("FooTest.NewWithALongName"))));
}

constexpr char kPythonSource[] =
    "class FooTest(unittest.TestCase):\n"
    "    def test_old(self):\n"
    "        pass\n"
    "\n"
    "    @mock.patch('x')\n"
    "    @mock.patch('y')\n"
    "    async def test_new(self):\n"
    "        pass\n";

// A unittest XML names a case by class and name.
std::string UnittestXml(std::string_view name) {
  return absl::StrCat(
      "<testsuites><testsuite><testcase classname=\"foo_test.FooTest\" "
      "name=\"",
      name, "\"/></testsuite></testsuites>\n");
}

TEST(CheckTest, ADecoratedAsyncTestMethodIsACaseOfItsDecorators) {
  // The hunk changes a decorator line only (line 5): it is test_new's.
  std::string hunk =
      "@@ -5 +5 @@\n-    @mock.patch('w')\n+    @mock.patch('x')\n";
  ScriptedRunner runner =
      CaseVariantRunner(hunk, "FAIL: test_new (foo_test.FooTest.test_new)",
                        "unused", kPythonSource, "dcfs/foo_test.py");
  runner.written_by_test[kVariantXml] = UnittestXml("test_old");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  runner.written_by_test[kVariantXml] = UnittestXml("test_new");
  ASSERT_OK_AND_ASSIGN(report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(
      report.reasons,
      ElementsAre(AllOf(PassedVariant(), HasSubstr("FooTest.test_new"))));
}

TEST(CheckTest, ABuildFailureNamingTheTestFileAcceptsEveryOwner) {
  ScriptedRunner runner = TwoOwnersRunner();
  runner.test_results[kFirstSha] =
      Exit(1, "ERROR: dcfs/foo_test.cc: no member 'Bar'\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_EQ(report.at_first.outcome, Outcome::kBuildFailed);
}

TEST(CheckTest, RejectsAFirstCommitThatTouchesCode) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[std::string("git diff-tree --no-commit-id --name-status -r "
                             "--no-renames --root ") +
                 kFirstSha] = Exit(0,
                                   "A\tdcfs/foo_test.cc\n"
                                   "M\tdcfs/foo.cc\n"
                                   "D\tdocs/old.md\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("dcfs/foo.cc"), HasSubstr("docs/old.md")));
  // Nothing was built or checked out.
  EXPECT_THAT(runner.Checkouts(), IsEmpty());
  EXPECT_THAT(runner.calls, Not(Contains(StartsWith("bazel"))));
}

// A capture as docs/rules/process/evidence-from-captures.md describes it,
// whose header records `exit_status`.
std::string CaptureText(int exit_status) {
  return absl::StrCat(
      "command: bazel test //dcfs:foo_test\ncwd: /ws\nexit: ", exit_status,
      "\ndate: 2026-12-06T00:00:00Z\n---\n"
      "exit: 7\n//dcfs:foo_test FAILED\n");
}

// HappyRunner whose first commit, with the subject `subject`, also adds
// `extra` (lines of `git diff-tree --name-status`), and whose capture
// docs/plan/notes/F12/captures/red.log records `exit_status`.
ScriptedRunner EvidenceRunner(std::string_view extra, int exit_status,
                              std::string_view subject = "F12: dcfs: tests") {
  ScriptedRunner runner = HappyRunner();
  runner.answers[std::string("git diff-tree --no-commit-id --name-status -r "
                             "--no-renames --root ") +
                 kFirstSha] = Exit(0, absl::StrCat("A\tdcfs/foo_test.cc\n"
                                                   "A\tdcfs/testdata/case.txt\n"
                                                   "M\tdcfs/BUILD.bazel\n",
                                                   extra));
  runner.answers[absl::StrCat("git log -1 --format=%s ", kFirstSha)] =
      Exit(0, absl::StrCat(subject, "\n"));
  runner.answers[absl::StrCat("git show ", kFirstSha,
                              ":docs/plan/notes/F12/captures/red.log")] =
      Exit(0, CaptureText(exit_status));
  return runner;
}

TEST(CheckTest, AcceptsAFailingCaptureAndTheChangesOwnRowBesideTheTests) {
  // Neither changes behaviour: the capture is the evidence of the red, and
  // the row is the record of the work.
  ScriptedRunner runner = EvidenceRunner(
      "A\tdocs/plan/notes/F12/captures/red.log\n"
      "A\tdocs/plan/followups/F12.tsv\n",
      kBazelTestsFailed);
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons, IsEmpty());
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:foo_test"));
}

TEST(CheckTest, RejectsACaptureWhoseHeaderRecordsNoFailure) {
  // The body's "exit: 7" is no header field.
  ScriptedRunner runner =
      EvidenceRunner("A\tdocs/plan/notes/F12/captures/red.log\n", 0);
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("docs/plan/notes/F12/captures/red.log")));
}

TEST(CheckTest, RejectsACaptureWhoseHeaderHasNoReadableExitStatus) {
  // No exit field before the header's end, one that is no number, a file
  // with neither a field nor a header's end, and a field no header's end
  // follows.
  for (std::string_view text : {"command: x\n---\nexit: 7\n",
                                "exit: seven\n---\n", "a log\n", "exit: 3\n"}) {
    ScriptedRunner runner = EvidenceRunner(
        "A\tdocs/plan/notes/F12/captures/red.log\n", kBazelTestsFailed);
    runner.answers[absl::StrCat("git show ", kFirstSha,
                                ":docs/plan/notes/F12/captures/red.log")] =
        Exit(0, std::string(text));
    ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
    EXPECT_THAT(report.reasons,
                ElementsAre(HasSubstr("docs/plan/notes/F12/captures/red.log")))
        << text;
  }
}

TEST(CheckTest, RejectsAPathThatIsNoFileOfANotesCaptures) {
  // A note with no directory, a captures directory of no note, and one
  // with no file in it.
  ScriptedRunner runner = EvidenceRunner(
      "A\tdocs/plan/notes/F12\n"
      "A\tdocs/plan/notes//captures/x.log\n"
      "A\tdocs/plan/notes/F12/captures/\n",
      kBazelTestsFailed);
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("docs/plan/notes/F12,"),
                          HasSubstr("docs/plan/notes//captures/x.log"),
                          HasSubstr("docs/plan/notes/F12/captures/,")));
}

TEST(CheckTest, RejectsALogOutsideACapturesDirectory) {
  ScriptedRunner runner = EvidenceRunner(
      "A\tdocs/plan/notes/F12/red.log\n"
      "A\tdocs/captures/red.log\n",
      kBazelTestsFailed);
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("docs/plan/notes/F12/red.log"),
                          HasSubstr("docs/captures/red.log")));
}

TEST(CheckTest, RejectsTheRowOfAnotherChange) {
  ScriptedRunner runner = EvidenceRunner(
      "A\tdocs/plan/followups/F13.tsv\n"
      "M\tdocs/plan/followups/F1.tsv\n"
      "A\tdocs/plan/followups/F12.md\n",
      kBazelTestsFailed);
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("docs/plan/followups/F13.tsv"),
                          HasSubstr("docs/plan/followups/F1.tsv"),
                          HasSubstr("docs/plan/followups/F12.md")));
}

TEST(NonTestFilesTest, ListsWhatIsNeitherATestFileNorEvidence) {
  // The squashed commit the history gate splits (tools/history_gate.sh): the
  // tests, their capture and the change's own row on one side, the code and
  // the docs on the other. A deleted capture is no evidence.
  ScriptedRunner runner = EvidenceRunner(
      "A\tdocs/plan/notes/F12/captures/red.log\n"
      "A\tdocs/plan/followups/F12.tsv\n"
      "M\tdcfs/foo.cc\n"
      "M\tREADME.md\n"
      "D\tdocs/plan/notes/F12/captures/old.log\n",
      kBazelTestsFailed);
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> files,
                       NonTestFiles(runner, kFirstSha));
  EXPECT_THAT(files, ElementsAre("dcfs/foo.cc", "README.md",
                                 "docs/plan/notes/F12/captures/old.log"));
}

TEST(NonTestFilesTest, ATestAndRepoShapeListRowsAreTestsOnly) {
  // A test repair whose rows on the ratchet lists move with it (the lists
  // are read only by repo_shape's checks, run as tests): nothing is left on
  // the side of the code, so the history gate does not split it.
  ScriptedRunner runner = EvidenceRunner(
      "M\ttest/qemu/run_qemu_verdict_test.sh\n"
      "M\ttools/repo_shape_guest_shell_lines.txt\n"
      "M\ttools/repo_shape_long_lines.txt\n"
      "M\ttools/repo_shape_step_numbers.txt\n",
      kBazelTestsFailed);
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> files,
                       NonTestFiles(runner, kFirstSha));
  EXPECT_THAT(files, IsEmpty());
}

TEST(NonTestFilesTest, CodeBesideARepoShapeListRowIsStillSplit) {
  // The code stays on its side; the row goes with the tests.
  ScriptedRunner runner = EvidenceRunner(
      "M\tdcfs/foo.cc\n"
      "M\ttools/repo_shape_long_lines.txt\n",
      kBazelTestsFailed);
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> files,
                       NonTestFiles(runner, kFirstSha));
  EXPECT_THAT(files, ElementsAre("dcfs/foo.cc"));
}

TEST(NonTestFilesTest, OnlyTheRepoShapeListsAreTestData) {
  // The style checks' allowlist is read by //tools:style_check too, a
  // py_binary; the checker itself, a list elsewhere or in a subdirectory, and
  // a deleted list are no test data.
  ScriptedRunner runner = EvidenceRunner(
      "M\ttools/style_checks_allow.txt\n"
      "M\ttools/repo_shape.py\n"
      "M\tdcfs/repo_shape_long_lines.txt\n"
      "M\ttools/repo_shape_lists/long_lines.txt\n"
      "M\ttools/repo_shape_long_lines.txt.orig\n"
      "D\ttools/repo_shape_sleeps.txt\n",
      kBazelTestsFailed);
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> files,
                       NonTestFiles(runner, kFirstSha));
  EXPECT_THAT(files,
              ElementsAre("tools/style_checks_allow.txt", "tools/repo_shape.py",
                          "dcfs/repo_shape_long_lines.txt",
                          "tools/repo_shape_lists/long_lines.txt",
                          "tools/repo_shape_long_lines.txt.orig",
                          "tools/repo_shape_sleeps.txt"));
}

TEST(CheckTest, AcceptsARepoShapeListRowBesideTheTests) {
  ScriptedRunner runner =
      EvidenceRunner("M\ttools/repo_shape_long_lines.txt\n", kBazelTestsFailed);
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons, IsEmpty());
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:foo_test"));
}

TEST(NonTestFilesTest, NeedsNoCleanTreeAndRunsNoBazel) {
  ScriptedRunner runner = HappyRunner();
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> files,
                       NonTestFiles(runner, kFirstSha));
  EXPECT_THAT(files, IsEmpty());
  EXPECT_THAT(runner.calls, Not(Contains("git status --porcelain")));
  EXPECT_THAT(runner.calls, Not(Contains(StartsWith("bazel "))));
  EXPECT_THAT(runner.calls, Not(Contains(StartsWith("git checkout "))));
}

TEST(CheckTest, RejectsARowWhenTheSubjectNamesNone) {
  ScriptedRunner runner =
      EvidenceRunner("A\tdocs/plan/followups/F12.tsv\n", kBazelTestsFailed,
                     "3.2: dcfs: tests of F12");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("docs/plan/followups/F12.tsv")));
}

TEST(CheckTest, RejectsARowWhoseNameIsNoFollowUpNumber) {
  // A subject's step label and an empty label name no follow-up row.
  ScriptedRunner step = EvidenceRunner("A\tdocs/plan/followups/3.2.tsv\n",
                                       kBazelTestsFailed, "3.2: dcfs: tests");
  ASSERT_OK_AND_ASSIGN(Report report, Check(step, OptionsOf(step)));
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("docs/plan/followups/3.2.tsv")));

  ScriptedRunner empty = EvidenceRunner("A\tdocs/plan/followups/.tsv\n",
                                        kBazelTestsFailed, ": dcfs: tests");
  ASSERT_OK_AND_ASSIGN(report, Check(empty, OptionsOf(empty)));
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("docs/plan/followups/.tsv")));

  ScriptedRunner letters = EvidenceRunner("A\tdocs/plan/followups/Fx.tsv\n",
                                          kBazelTestsFailed, "Fx: dcfs: tests");
  ASSERT_OK_AND_ASSIGN(report, Check(letters, OptionsOf(letters)));
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("docs/plan/followups/Fx.tsv")));

  // "F" with no digit after it is no row's name either.
  ScriptedRunner bare = EvidenceRunner("A\tdocs/plan/followups/F.tsv\n",
                                       kBazelTestsFailed, "F: dcfs: tests");
  ASSERT_OK_AND_ASSIGN(report, Check(bare, OptionsOf(bare)));
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("docs/plan/followups/F.tsv")));
}

TEST(CheckTest, AcceptsTheRowASubjectNamesAfterItsKind) {
  // docs/rules/style/commit-subject.md: a row-owned change's subject is
  // "plan: F<n>: ", "process: F<n>: ", "notes: F<n>: " or "agents: F<n>: ".
  for (std::string_view kind : {"plan", "process", "notes", "agents"}) {
    ScriptedRunner runner =
        EvidenceRunner("A\tdocs/plan/followups/F12.tsv\n", kBazelTestsFailed,
                       absl::StrCat(kind, ": F12: dcfs: tests"));
    ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
    EXPECT_THAT(report.reasons, IsEmpty()) << kind;
  }
}

TEST(CheckTest, RejectsARowAfterAKindThatOwnsNoRow) {
  ScriptedRunner runner = EvidenceRunner("A\tdocs/plan/followups/F12.tsv\n",
                                         kBazelTestsFailed, "dcfs: F12: tests");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("docs/plan/followups/F12.tsv")));
  // The reason names the rule the tool applies.
  EXPECT_THAT(
      report.reasons,
      ElementsAre(HasSubstr("nor the row its subject names as its owner")));
}

TEST(CheckTest, RejectsADeletedCaptureAndADeletedRow) {
  ScriptedRunner runner = EvidenceRunner(
      "D\tdocs/plan/notes/F12/captures/red.log\n"
      "D\tdocs/plan/followups/F12.tsv\n",
      kBazelTestsFailed);
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("docs/plan/notes/F12/captures/red.log"),
                          HasSubstr("docs/plan/followups/F12.tsv")));
}

TEST(CheckTest, RejectsAFirstCommitOfEvidenceAlone) {
  ScriptedRunner runner = EvidenceRunner("", kBazelTestsFailed);
  runner.answers[std::string("git diff-tree --no-commit-id --name-status -r "
                             "--no-renames --root ") +
                 kFirstSha] = Exit(0,
                                   "A\tdocs/plan/notes/F12/captures/red.log\n"
                                   "A\tdocs/plan/followups/F12.tsv\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("changes no test file (only build files, "
                                    "deletions or evidence)")));
}

TEST(CheckTest, RejectsAFirstCommitWithNoFiles) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[std::string("git diff-tree --no-commit-id --name-status -r "
                             "--no-renames --root ") +
                 kFirstSha] = Exit(0, "");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, ElementsAre(HasSubstr("touches no file")));
}

TEST(CheckTest, RejectsTestFilesNoTestTargetOwns) {
  ScriptedRunner runner = HappyRunner();
  runner.graph = {TestRule("//dcfs:other_test", {"//dcfs:other_test.cc"})};
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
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
  runner.graph = {TestRule("//:x_test", {"//:x_test.py"})};
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.targets, ElementsAre("//:x_test"));
}

TEST(CheckTest, RefusesADirtyTreeBeforeTouchingGit) {
  ScriptedRunner runner = HappyRunner();
  runner.answers["git status --porcelain"] = Exit(0, " M dcfs/foo.cc\n");
  EXPECT_THAT(Check(runner, OptionsOf(runner)),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("uncommitted")));
  EXPECT_THAT(runner.Checkouts(), IsEmpty());
}

TEST(CheckTest, NoCommandToRunBazelIsNoVerdictAndRunsNothing) {
  ScriptedRunner runner = HappyRunner();
  Options options = OptionsOf(runner);
  options.bazel = {};
  EXPECT_THAT(Check(runner, options),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("no command to run Bazel")));
  EXPECT_THAT(runner.calls, IsEmpty());
}

TEST(CheckTest, RefusesAFirstCommitThatIsNotAnAncestorOfTheLast) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[std::string("git merge-base --is-ancestor ") + kFirstSha +
                 " " + kLastSha] = Exit(1, "");
  EXPECT_THAT(
      Check(runner, OptionsOf(runner)),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("ancestor")));
  EXPECT_THAT(runner.Checkouts(), IsEmpty());
}

TEST(CheckTest, RestoresTheStartingCommitWhenDetached) {
  ScriptedRunner runner = HappyRunner();
  runner.head = "3333";
  runner.answers["git rev-parse --abbrev-ref HEAD"] = Exit(0, "HEAD\n");
  runner.answers["git rev-parse HEAD"] = Exit(0, "3333\n");
  ASSERT_THAT(Check(runner, OptionsOf(runner)), IsOk());
  EXPECT_EQ(runner.Checkouts().back(), "git checkout -q 3333");
}

TEST(CheckTest, RestoresTheStartingBranchWhenBazelItselfBreaks) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] = Exit(2, "FATAL: bazel crashed\n");
  EXPECT_THAT(Check(runner, OptionsOf(runner)),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 2")));
  EXPECT_EQ(runner.Checkouts().back(), "git checkout -q step-x");
}

std::string DiffTree() {
  return absl::StrCat(
      "git diff-tree --no-commit-id --name-status -r --no-renames --root ",
      kFirstSha);
}

TEST(CheckTest, ATargetThatPassesWhileAnotherFailsIsReportedNotRejected) {
  // //dcfs:data_test only reads the changed test data; its own sources did not
  // change, so it may pass at the first commit.
  ScriptedRunner runner = HappyRunner();
  runner.graph.push_back(
      TestRule("//dcfs:data_test", {}, {"//dcfs:testdata/case.txt"}));
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:data_test                  PASSED in 1s\n"
           "//dcfs:foo_test                   FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(report.at_first.passed, ElementsAre("//dcfs:data_test"));
  EXPECT_THAT(FormatReport(report),
              HasSubstr("passed at first: //dcfs:data_test"));
}

// What `bazel test --keep_going` prints for an explicitly named target that is
// incompatible with the configuration (a `target_compatible_with` the host does
// not satisfy), modelled on the text of Bazel's platforms page
// (https://bazel.build/extending/platforms), not on a captured transcript, and
// the generic lines that follow from it. The page prints the notice with the
// `ERROR:` prefix, so `prefix` takes it too.
std::string IncompatibleNotice(std::string_view target,
                               std::string_view prefix = "WARNING") {
  return absl::StrCat(
      prefix, ": Target ", target,
      " is incompatible and cannot be built, but was explicitly requested.\n"
      "Dependency chain:\n"
      "    ",
      target,
      " (045fb7)   <-- target platform (@@platforms//host:host) didn't "
      "satisfy constraint @@platforms//:incompatible\n"
      "ERROR: command succeeded, but not all targets were analyzed\n"
      "ERROR: Build did NOT complete successfully\n");
}

TEST(CheckTest, AFixesTestSkippedAtTheCommitIsRefused) {
  // A skip is no pass: the named test must be shown to pass at the commit.
  ScriptedRunner runner = GreenRunner();
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:baz_test                FAILED in 1s\n");
  runner.test_results[kLastSha] =
      Exit(1, IncompatibleNotice("//dcfs:baz_test") +
                  "//dcfs:bar_test                PASSED in 1s\n"
                  "//dcfs:foo_test                PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(
      Report report, Check(runner, FixesOptions(runner, {"//dcfs:baz_test"})));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(AllOf(HasSubstr("//dcfs:baz_test"),
                             HasSubstr("did not pass at the last commit"))));
}

TEST(CheckTest, AnIncompatibleOwnerIsSkippedNamedAndTheRestJudged) {
  // //dcfs:asan_test reads the changed data file but needs --config=asan.
  ScriptedRunner runner = HappyRunner();
  runner.graph.push_back(
      TestRule("//dcfs:asan_test", {}, {"//dcfs:testdata/case.txt"}));
  runner.test_results[kFirstSha] =
      Exit(1, IncompatibleNotice("//dcfs:asan_test") +
                  "//dcfs:foo_test                   FAILED in 1s\n");
  runner.test_results[kLastSha] =
      Exit(0, "//dcfs:foo_test                   PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons, IsEmpty());
  EXPECT_TRUE(report.Accepted());
  EXPECT_EQ(report.at_first.outcome, Outcome::kTestsFailed);
  EXPECT_EQ(report.at_last.outcome, Outcome::kPassed);
  EXPECT_THAT(report.at_first.passed, Not(Contains("//dcfs:asan_test")));
  EXPECT_THAT(FormatReport(report),
              HasSubstr("skipped (incompatible): //dcfs:asan_test"));
  // The last commit runs only the owners that ran.
  EXPECT_THAT(runner.calls,
              Contains("bazel test --keep_going --test_output=errors "
                       "--color=no --curses=no //dcfs:foo_test"));
}

TEST(CheckTest, ASliceWhoseEveryOwnerIsIncompatibleIsRejectedNamingThem) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] =
      Exit(1, IncompatibleNotice("//dcfs:foo_test") +
                  "ERROR: No test targets were found, yet testing was "
                  "requested\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(
      report.reasons,
      ElementsAre(AllOf(HasSubstr("//dcfs:foo_test"), HasSubstr("skipped"),
                        HasSubstr("nothing was shown to fail"))));
  EXPECT_EQ(report.at_first.outcome, Outcome::kNotRun);
  EXPECT_THAT(FormatReport(report), Not(HasSubstr("at first")));
  EXPECT_THAT(FormatReport(report),
              HasSubstr("skipped (incompatible): //dcfs:foo_test"));
  // Nothing passed or failed, so there is no last commit to run.
  EXPECT_EQ(absl::c_count_if(runner.calls,
                             [](const std::string &call) {
                               return call.starts_with("bazel test ");
                             }),
            1);
}

TEST(CheckTest, AnAnalysisErrorOfAnotherReasonBesideASkipIsStillAFailure) {
  ScriptedRunner runner = HappyRunner();
  runner.graph.push_back(
      TestRule("//dcfs:asan_test", {}, {"//dcfs:testdata/case.txt"}));
  runner.test_results[kFirstSha] =
      Exit(1, IncompatibleNotice("//dcfs:asan_test") +
                  "ERROR: /ws/other/BUILD.bazel:3:1: Analysis of target "
                  "'//other:lib' failed\n"
                  "//dcfs:foo_test                   FAILED TO BUILD\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_EQ(report.at_first.outcome, Outcome::kBuildFailed);
  EXPECT_THAT(report.at_first.errors,
              Contains(HasSubstr("Analysis of target '//other:lib' failed")));
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("errors that name no test file")));
  EXPECT_THAT(FormatReport(report),
              HasSubstr("skipped (incompatible): //dcfs:asan_test"));
}

TEST(CheckTest, ANoticeWithTheErrorPrefixIsASkipToo) {
  ScriptedRunner runner = HappyRunner();
  runner.graph.push_back(
      TestRule("//dcfs:asan_test", {}, {"//dcfs:testdata/case.txt"}));
  runner.test_results[kFirstSha] =
      Exit(1, IncompatibleNotice("//dcfs:asan_test", "ERROR") +
                  "//dcfs:foo_test                   FAILED in 1s\n");
  runner.test_results[kLastSha] =
      Exit(0, "//dcfs:foo_test                   PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons, IsEmpty());
  EXPECT_EQ(report.at_first.outcome, Outcome::kTestsFailed);
  EXPECT_THAT(FormatReport(report),
              HasSubstr("skipped (incompatible): //dcfs:asan_test"));
}

TEST(CheckTest, ANoticeThatNamesNoLabelIsNotASkip) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] = Exit(1, IncompatibleNotice("something"));
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_EQ(report.at_first.outcome, Outcome::kBuildFailed);
  EXPECT_THAT(FormatReport(report), Not(HasSubstr("skipped (incompatible)")));
}

TEST(CheckTest, ATargetThatFailedToBuildBesideASkipIsStillABuildFailure) {
  ScriptedRunner runner = HappyRunner();
  runner.graph.push_back(
      TestRule("//dcfs:asan_test", {}, {"//dcfs:testdata/case.txt"}));
  runner.test_results[kFirstSha] =
      Exit(1, IncompatibleNotice("//dcfs:asan_test") +
                  "//dcfs:foo_test                   FAILED TO BUILD\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_EQ(report.at_first.outcome, Outcome::kBuildFailed);
}

// A skip beside one more output line, with the owner `//dcfs:asan_test` skipped
// and `//dcfs:foo_test` failing: the first commit's output is the notice, then
// `extra`, then foo_test's FAILED line.
ScriptedRunner SkipRunner(std::string_view extra) {
  ScriptedRunner runner = HappyRunner();
  runner.graph.push_back(
      TestRule("//dcfs:asan_test", {}, {"//dcfs:testdata/case.txt"}));
  runner.test_results[kFirstSha] =
      Exit(1, absl::StrCat(IncompatibleNotice("//dcfs:asan_test"), extra,
                           "//dcfs:foo_test                   FAILED in 1s\n"));
  runner.test_results[kLastSha] =
      Exit(0, "//dcfs:foo_test                   PASSED in 1s\n");
  return runner;
}

TEST(CheckTest, ATargetLineWithoutTheNoticeIsNotASkip) {
  ScriptedRunner runner = SkipRunner(
      "Target //dcfs:foo_test up-to-date:\n"
      "WARNING: Target @other//pkg:t is no notice\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.at_first.skipped, ElementsAre("//dcfs:asan_test"));
}

TEST(CheckTest, ANoticeNamingAnExternalTargetIsASkip) {
  ScriptedRunner runner = SkipRunner(IncompatibleNotice("@other//pkg:t"));
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.at_first.skipped,
              ElementsAre("//dcfs:asan_test", "@other//pkg:t"));
}

TEST(CheckTest, ATargetNamedByTwoNoticesIsSkippedOnce) {
  ScriptedRunner runner = SkipRunner(IncompatibleNotice("//dcfs:asan_test"));
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.at_first.skipped, ElementsAre("//dcfs:asan_test"));
}

TEST(CheckTest, AnExternalTargetThatFailedToBuildBesideASkipIsABuildFailure) {
  ScriptedRunner runner = SkipRunner("@other//pkg:t   FAILED TO BUILD\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_EQ(report.at_first.outcome, Outcome::kBuildFailed);
}

TEST(CheckTest, ATargetWithNoStatusBesideASkipIsABuildFailure) {
  ScriptedRunner runner = SkipRunner("//dcfs:other_test   NO STATUS\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_EQ(report.at_first.outcome, Outcome::kBuildFailed);
}

TEST(CheckTest, TheSkippedTargetsOwnBuildLineIsNotAnotherTargetFailing) {
  ScriptedRunner runner = SkipRunner("//dcfs:asan_test   NO STATUS\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_EQ(report.at_first.outcome, Outcome::kTestsFailed);
}

TEST(CheckTest, OtherSummaryLinesDoNotHideATargetWithNoStatusBesideASkip) {
  ScriptedRunner runner = SkipRunner(
      "//dcfs:a_test   NO RESULT yet\n"
      "//dcfs:b_test   FAILED in 1s\n"
      "//dcfs:c_test   SKIPPED\n"
      "//dcfs:e_test   NO STATUS\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_EQ(report.at_first.outcome, Outcome::kBuildFailed);
}

TEST(CheckTest, SummaryLinesOfOtherWordsAloneBesideASkipJudgeTheTests) {
  ScriptedRunner runner = SkipRunner(
      "//dcfs:a_test   NO RESULT yet\n"
      "//dcfs:b_test   FAILED in 1s\n"
      "//dcfs:c_test   SKIPPED\n"
      "//dcfs:e_test   NO BUILD\n"
      "//dcfs:f_test   PASSED\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_EQ(report.at_first.outcome, Outcome::kTestsFailed);
}

TEST(CheckTest, ASkipBesideATestFailureKeepsTheTestsFailedOutcome) {
  ScriptedRunner runner = SkipRunner("");
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           IncompatibleNotice("//dcfs:asan_test") +
               "//dcfs:foo_test                   FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_EQ(report.at_first.outcome, Outcome::kTestsFailed);
}

TEST(CheckTest, AnOwnerSkippedAtTheLastCommitIsRejectedNamingIt) {
  // asan_test compiles the changed source: it is the slice's own, ran and
  // failed at the first commit, and must be shown to pass at the last.
  ScriptedRunner runner = HappyRunner();
  runner.graph.push_back(TestRule("//dcfs:asan_test", {"//dcfs:foo_test.cc"}));
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:asan_test                  FAILED in 1s\n"
           "//dcfs:foo_test                   FAILED in 1s\n");
  runner.test_results[kLastSha] =
      Exit(1, IncompatibleNotice("//dcfs:asan_test") +
                  "//dcfs:foo_test                   PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(AllOf(HasSubstr("//dcfs:asan_test"),
                             HasSubstr("last commit"), HasSubstr("skipped"))));
}

TEST(CheckTest, EveryTargetSkippedAtTheLastCommitIsRejected) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kLastSha] =
      Exit(1, IncompatibleNotice("//dcfs:foo_test") +
                  "ERROR: No test targets were found, yet testing was "
                  "requested\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(AllOf(HasSubstr("//dcfs:foo_test"),
                             HasSubstr("last commit"), HasSubstr("skipped"))));
}

TEST(CheckTest, AReaderFirstRunAtTheLastCommitAndSkippedThereIsDropped) {
  // bar_test reads the slice's data but is not its own, so it first runs at
  // the last commit; skipped there as incompatible, it is dropped, as it would
  // have been at the first commit.
  ScriptedRunner runner = HappyRunner();
  runner.graph.push_back(TestRule("//dcfs:bar_test", {"//dcfs:bar_test.cc"},
                                  {"//dcfs:testdata/case.txt"}));
  runner.test_results[kLastSha] =
      Exit(1, IncompatibleNotice("//dcfs:bar_test") +
                  "//dcfs:foo_test                   PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.at_last.skipped, ElementsAre("//dcfs:bar_test"));
  EXPECT_THAT(FormatReport(report),
              HasSubstr("skipped (incompatible): //dcfs:bar_test"));
}

TEST(CheckTest, ASkippedOwnerTheSliceOwnsIsRefusedNamingIt) {
  // //dcfs:asan_test compiles the changed source, so it is the slice's own; a
  // data-only reader failing beside it must not carry the slice.
  ScriptedRunner runner = HappyRunner();
  runner.graph.push_back(TestRule("//dcfs:asan_test", {"//dcfs:foo_test.cc"}));
  runner.test_results[kFirstSha] =
      Exit(1, IncompatibleNotice("//dcfs:asan_test") +
                  "//dcfs:foo_test                   FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(AllOf(HasSubstr("//dcfs:asan_test"),
                             HasSubstr("run it under its config"))));
}

TEST(CheckTest, AnAnalysisErrorOfAnOwnerThatIsNotIncompatibleIsNotASkip) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] =
      Exit(1,
           "ERROR: /ws/dcfs/BUILD.bazel:12:1: Analysis of target "
           "'//dcfs:foo_test' failed\n"
           "ERROR: command succeeded, but not all targets were analyzed\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_EQ(report.at_first.outcome, Outcome::kBuildFailed);
  EXPECT_THAT(FormatReport(report), Not(HasSubstr("skipped")));
}

TEST(CheckTest, RejectsATargetWhoseOwnSourceChangedAndStillPasses) {
  ScriptedRunner runner = HappyRunner();
  runner.graph.push_back(
      TestRule("//dcfs:data_test", {}, {"//dcfs:testdata/case.txt"}));
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_test                   PASSED in 1s\n"
           "//dcfs:data_test                  FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("//dcfs:foo_test passed at the first "
                                    "commit")));
}

// The graph when a lint-style test, //dcfs:lint_test, reads every source of the
// package as data: both tests read dcfs/foo_test.cc, but only //dcfs:foo_test
// has the file in its srcs.
ScriptedRunner LintRunner() {
  ScriptedRunner runner = HappyRunner();
  runner.graph.push_back(
      TestRule("//dcfs:lint_test", {"//dcfs:lint_test.py"},
               {"//dcfs:foo_test.cc", "//dcfs:testdata/case.txt"}));
  return runner;
}

// A test that reads a changed source only as data is not a test whose
// own source changed, so it may pass at the first commit.
TEST(CheckTest, ATestThatOnlyReadsTheChangedSourceAsDataMayPass) {
  ScriptedRunner runner = LintRunner();
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_test                   FAILED in 1s\n"
           "//dcfs:lint_test                  PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons, IsEmpty());
  EXPECT_THAT(report.at_first.passed, ElementsAre("//dcfs:lint_test"));
}

// A test with the changed file in its srcs must fail at the first
// commit, and the lint-style test beside it is not named in the reason.
TEST(CheckTest, ATestWithTheChangedFileInItsSrcsMustFailEvenBesideALintTest) {
  ScriptedRunner runner = LintRunner();
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_test                   PASSED in 1s\n"
           "//dcfs:lint_test                  PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("//dcfs:foo_test passed at the first "
                                 "commit")));
  EXPECT_THAT(report.reasons, Not(Contains(HasSubstr("//dcfs:lint_test "
                                                     "passed at the first "
                                                     "commit"))));
}

// The owners come from a graph Bazel built before the tool ran, so the tool
// runs no `bazel query` for them (tools/test_graph.h); it queries only a BUILD
// file whose calls buildozer cannot name (below). Here, with no such file,
// Bazel is run for `bazel test` only.
TEST(CheckTest, StartsNoBazelButBazelTest) {
  ScriptedRunner runner = HappyRunner();
  ASSERT_THAT(Check(runner, OptionsOf(runner)), IsOk());
  EXPECT_THAT(runner.calls, Contains(StartsWith("bazel test ")));
  for (const std::string &call : runner.calls) {
    // Besides the run, only the question where its test logs are.
    if (call.starts_with("bazel ") && !call.starts_with("bazel info ")) {
      EXPECT_THAT(call, StartsWith("bazel test ")) << call;
    }
    if (call.starts_with("bazel info ")) {
      EXPECT_THAT(call, EndsWith(" bazel-testlogs")) << call;
    }
  }
}

TEST(CheckTest, ABuildFailureNamingNeitherATestFileNorATargetIsRefused) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] = Exit(1, "ERROR: unrelated/BUILD:3: boom\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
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
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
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
  EXPECT_THAT(Check(runner, OptionsOf(runner)),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 128")));
}

TEST(CheckErrorsTest, UnknownRevision) {
  ScriptedRunner runner = HappyRunner();
  runner.answers["git rev-parse --verify LAST^{commit}"] =
      Exit(kGitFatal, "bad");
  EXPECT_THAT(Check(runner, OptionsOf(runner)),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 128")));
  EXPECT_THAT(runner.Checkouts(), IsEmpty());
}

TEST(CheckErrorsTest, UnreadableDiffTree) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[DiffTree()] = Exit(0, "garbage\n");
  EXPECT_THAT(
      Check(runner, OptionsOf(runner)),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("unreadable line")));
}

TEST(CheckErrorsTest, ACaptureThatCannotBeShownIsNoVerdict) {
  ScriptedRunner runner = EvidenceRunner(
      "A\tdocs/plan/notes/F12/captures/red.log\n", kBazelTestsFailed);
  runner.answers[absl::StrCat("git show ", kFirstSha,
                              ":docs/plan/notes/F12/captures/red.log")] =
      Exit(kGitFatal, "bad object");
  EXPECT_THAT(Check(runner, OptionsOf(runner)),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 128")));
}

TEST(CheckErrorsTest, ASubjectThatCannotBeReadIsNoVerdict) {
  ScriptedRunner runner =
      EvidenceRunner("A\tdocs/plan/followups/F12.tsv\n", kBazelTestsFailed);
  runner.answers[absl::StrCat("git log -1 --format=%s ", kFirstSha)] =
      Exit(kGitFatal, "bad revision");
  EXPECT_THAT(Check(runner, OptionsOf(runner)),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 128")));
}

TEST(CheckErrorsTest, TestFileInNoBazelPackage) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[absl::StrCat("git cat-file -e ", kFirstSha,
                              ":dcfs/BUILD.bazel")] = Exit(kGitFatal, "");
  runner.answers[absl::StrCat("git cat-file -e ", kFirstSha, ":BUILD.bazel")] =
      Exit(kGitFatal, "");
  EXPECT_THAT(Check(runner, OptionsOf(runner)),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("no Bazel package")));
}

TEST(CheckErrorsTest, ATestListNamingATestTheGraphLacksIsNoVerdict) {
  ScriptedRunner runner = HappyRunner();
  Options options = OptionsOf(runner);
  options.test_list = "//dcfs:foo_test\n//dcfs:ghost_test\n";
  EXPECT_THAT(Check(runner, options),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("ghost_test")));
  EXPECT_THAT(runner.Checkouts(), IsEmpty());
}

TEST(CheckErrorsTest, AnEmptyTestListIsNoVerdict) {
  ScriptedRunner runner = HappyRunner();
  Options options = OptionsOf(runner);
  options.test_list = "";
  EXPECT_THAT(Check(runner, options),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("no test")));
}

TEST(CheckErrorsTest, CheckoutOfTheFirstCommitFailsAndTheBranchIsRestored) {
  ScriptedRunner runner = HappyRunner();
  runner.failing_checkouts.insert(
      absl::StrCat("git checkout -q --detach ", kFirstSha));
  EXPECT_THAT(
      Check(runner, OptionsOf(runner)),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("cannot checkout")));
  EXPECT_EQ(runner.Checkouts().back(), "git checkout -q step-x");
}

TEST(CheckErrorsTest, RestoringTheBranchFailsAfterASuccessfulCheck) {
  ScriptedRunner runner = HappyRunner();
  runner.failing_checkouts.insert("git checkout -q step-x");
  EXPECT_THAT(
      Check(runner, OptionsOf(runner)),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("cannot checkout")));
}

TEST(CheckErrorsTest, RestoringFailsAfterBazelBroke) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] = Exit(2, "FATAL: bazel crashed\n");
  runner.failing_checkouts.insert("git checkout -q step-x");
  EXPECT_THAT(Check(runner, OptionsOf(runner)),
              StatusIs(absl::StatusCode::kInternal,
                       AllOf(HasSubstr("exit 2"),
                             HasSubstr("restoring step-x failed"))));
}

// The gate (tools/agents/bazel_gate.py) prints `bazel_gate: ...` and exits 1
// when it cannot run Bazel, which is also the code of a failed Bazel build.
constexpr char kGateRefusal[] =
    "bazel_gate: refusing to run /w/bin/bazel: it is a script that runs "
    "bazel_gate\n";

TEST(CheckErrorsTest, AGateThatRefusesAtTheFirstCommitIsNoVerdict) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] = Exit(1, kGateRefusal);
  EXPECT_THAT(Check(runner, OptionsOf(runner)),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("bazel_gate: refusing to run")));
}

TEST(CheckErrorsTest, AGateThatRefusesAtTheLastCommitIsNoVerdict) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kLastSha] = Exit(1, kGateRefusal);
  EXPECT_THAT(Check(runner, OptionsOf(runner)),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("bazel_gate: refusing to run")));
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

TEST(BuildRuleViolationsTest, ACallOfAMacroNamedLikeATestSuiteIsAllowed) {
  EXPECT_THAT(
      Violations({{.kind = "refusals_test_suite", .name = "refusals_test"}},
                 {{.kind = "refusals_test_suite",
                   .name = "refusals_test",
                   .others = {{"size", "\"small\"", "small"}}}}),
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
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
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
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted());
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
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons, IsEmpty());
  EXPECT_THAT(runner.Checkouts().back(), "git checkout -q step-x");
}

TEST(CheckTest, ANewFilegroupAProductionRuleUsesIsRefused) {
  ScriptedRunner runner = HappyRunner();
  ScriptBuildFile(runner, kFirstSha, "dcfs",
                  {{.kind = "sh_test", .name = "foo_test"}, kFixtureFilegroup});
  runner.graph.push_back(
      {.name = "//dcfs:lib", .inputs = {"//dcfs:fixtures"}, .is_test = false});
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons, ElementsAre(AllOf(HasSubstr("//dcfs:fixtures"),
                                                HasSubstr("//dcfs:lib"))));
}

TEST(CheckTest, ATestonlyFilegroupNeedsNoQueryOfItsUsers) {
  ScriptedRunner runner = HappyRunner();
  ScriptBuildFile(runner, kFirstSha, "dcfs",
                  {{.kind = "filegroup", .name = "fixtures", .testonly = "1"}});
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons, IsEmpty());
  EXPECT_THAT(runner.calls,
              Not(Contains(HasSubstr("attr(testonly, 1, //...)"))));
}

TEST(CheckTest, BuildozerReadsTheTreeOfEachCommitAndRunsNoEditingCommand) {
  ScriptedRunner runner = HappyRunner();
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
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
  runner.answers["/pinned/buildozer print kind startline endline //dcfs:*"] =
      Exit(0, "");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, [&] {
                         Options options = OptionsOf(runner);
                         options.buildozer = "/pinned/buildozer";
                         return options;
                       }()));
  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(runner.calls, Contains(StartsWith("/pinned/buildozer print ")));
  EXPECT_THAT(runner.calls, Not(Contains(StartsWith("buildozer "))));
}

TEST(CheckTest, RejectsACommitThatOnlyChangesABuildFile) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[DiffTree()] = Exit(0, "M\tdcfs/BUILD.bazel\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, ElementsAre(HasSubstr("changes no test file")));
  EXPECT_THAT(runner.Checkouts(), IsEmpty());
  EXPECT_THAT(runner.calls, Not(Contains(StartsWith("bazel"))));
}

TEST(CheckTest, ADeletedTestFileIsNotQueried) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[DiffTree()] =
      Exit(0, "A\tdcfs/foo_test.cc\nD\tdcfs/old_test.cc\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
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
  runner.graph = {TestRule("//tools:style_matchers_test", {},
                           {"//tools/style_matchers:banned_std_bad.cc"})};
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//tools:style_matchers_test            FAILED in 9s\n");
  runner.test_results[kLastSha] =
      Exit(0, "//tools:style_matchers_test            PASSED in 9s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons, IsEmpty());
  EXPECT_THAT(report.targets, ElementsAre("//tools:style_matchers_test"));
}

TEST(CheckTest, ACommitThatOnlyDeletesTestsIsRejected) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[DiffTree()] = Exit(0, "D\tdcfs/old_test.cc\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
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

TEST(CheckTest, ATestThatDoesNotReadTheChangedFileIsNoOwner) {
  // reader_test reads the changed data and other_test, beside it, does not: a
  // slice of data only is not accepted on other_test failing.
  ScriptedRunner runner = HappyRunner();
  runner.answers[DiffTree()] = Exit(0, "A\tdcfs/testdata/case.txt\n");
  runner.graph = {
      TestRule("//dcfs:reader_test", {}, {"//dcfs:testdata/case.txt"}),
      TestRule("//dcfs:other_test")};
  runner.test_results[kFirstSha] =
      Exit(0, "//dcfs:reader_test             PASSED in 1s\n");
  runner.test_results[kLastSha] =
      Exit(0, "//dcfs:reader_test             PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:reader_test"));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, Contains(HasSubstr("every test passed")));
}

TEST(CheckTest, ABuildErrorNamingAnotherTargetWithTheSamePrefixIsRefused) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] =
      Exit(1, "ERROR: no such target '//dcfs:foo_test_extra'\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("name no test file or target")));
  // The target itself, quoted or at the end of a sentence, is named.
  for (const char *error : {"ERROR: no such target '//dcfs:foo_test'\n",
                            "ERROR: could not build //dcfs:foo_test.\n"}) {
    ScriptedRunner named = HappyRunner();
    named.test_results[kFirstSha] = Exit(1, error);
    ASSERT_OK_AND_ASSIGN(Report found, Check(named, OptionsOf(named)));
    EXPECT_TRUE(found.Accepted()) << error;
  }
}

TEST(CheckTest, ABuildErrorNamingAnotherFileWithTheSameNameInsideIsRefused) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] = Exit(1,
                                        "ERROR: dcfs/foo_test.cc.orig:3:1: x\n"
                                        "ERROR: olddcfs/foo_test.cc:3:1: y\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("name no test file or target")));
}

// The label of the file at `path` in a package that is its directory.
std::string LabelOfFile(std::string_view path) {
  size_t slash = path.rfind('/');
  return absl::StrCat("//", path.substr(0, slash), ":", path.substr(slash + 1));
}

// Where the scripted load statements start in a BUILD file, and the lines each
// takes with the blank ones between (chosen; the tests read them back).
constexpr int kFirstLoadLine = 3;
constexpr int kLoadStride = 3;

// Scripts `git grep` so that the BUILD file of each of `packages` loads each
// of `files` (the label on the line after `load(`, as buildifier breaks a
// long one, in the first).
void ScriptLoads(ScriptedRunner &runner, const std::vector<std::string> &files,
                 const std::vector<std::string> &packages) {
  std::string output;
  for (const std::string &package : packages) {
    int line = kFirstLoadLine;
    for (const std::string &file : files) {
      std::string build = absl::StrCat(package, "/BUILD.bazel");
      absl::StrAppend(&output, build, ":", line, ":load(\n", build, "-",
                      line + 1, "-    \"", LabelOfFile(file), "\",\n");
      line += kLoadStride;
    }
  }
  runner.answers[kGrepLoads] = Exit(output.empty() ? 1 : 0, output);
}

// Tests of the names, one per line, that read nothing of the slice.
std::vector<GraphRule> TestsNamed(std::string_view lines) {
  std::vector<GraphRule> rules;
  for (std::string_view name : absl::StrSplit(lines, '\n', absl::SkipEmpty())) {
    rules.push_back(TestRule(std::string(name)));
  }
  return rules;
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
  ScriptLoads(r, {"dcfs/foo_test.bzl"}, {"dcfs"});
  r.graph = TestsNamed("//dcfs:foo_analysis_test\n//dcfs:old_test\n");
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

// A new sh_test named `name` that reads the data file
// dcfs/testdata/new_case.cfg the first commit adds.
FileRule NewTest(std::string name = "new_test", int line = kDefaultStartLine) {
  return {.kind = "sh_test",
          .name = std::move(name),
          .others = {{"data", "[\"testdata/new_case.cfg\"]",
                      "[testdata/new_case.cfg]"}},
          .line = line};
}

// A slice whose first commit adds the test target //dcfs:new_test to
// dcfs/BUILD.bazel with the data file dcfs/testdata/new_case.cfg it owns. The
// test graph is main's, so it has neither: only old_test, which reads nothing
// of the slice.
ScriptedRunner NewTargetRunner() {
  ScriptedRunner r = HappyRunner();
  r.answers[DiffTree()] = Exit(0,
                               "A\tdcfs/testdata/new_case.cfg\n"
                               "M\tdcfs/BUILD.bazel\n");
  r.graph = {TestRule("//dcfs:old_test")};
  ScriptBuildFile(r, kParentSha, "dcfs", {OldTest()});
  ScriptBuildFile(r, kFirstSha, "dcfs", {OldTest(), NewTest()});
  r.test_results[kFirstSha] = Exit(kBazelTestsFailed,
                                   "//dcfs:new_test                FAILED in "
                                   "1s\n");
  r.test_results[kLastSha] =
      Exit(0, "//dcfs:new_test                PASSED in 1s\n");
  return r;
}

TEST(CheckTest, ANewTargetOwnsTheNewFilesItReadsAndMustFailFirst) {
  ScriptedRunner runner = NewTargetRunner();
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:new_test"));
  EXPECT_THAT(report.at_first.failing, ElementsAre("//dcfs:new_test"));
  // The scripted runner answers by commit: the lines say what ran where.
  EXPECT_THAT(BazelTests(runner), ElementsAre(TestLine("//dcfs:new_test"),
                                              TestLine("//dcfs:new_test")));
  EXPECT_EQ(runner.Checkouts().back(), "git checkout -q step-x");
}

TEST(CheckTest, ANewTargetThatPassesAtTheFirstCommitIsRefused) {
  ScriptedRunner runner = NewTargetRunner();
  runner.test_results[kFirstSha] =
      Exit(0, "//dcfs:new_test                PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(AllOf(HasSubstr("//dcfs:new_test"),
                             HasSubstr("passed at the first commit"))));
}

TEST(CheckTest, ANewTargetWhoseBuildFailureNamesNothingOfTheSliceIsRefused) {
  ScriptedRunner runner = NewTargetRunner();
  runner.test_results[kFirstSha] = Exit(1, "ERROR: /elsewhere: no such tool\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, Contains(HasSubstr("name no test file")));
}

TEST(CheckTest, ANewTargetThatFailsToBuildNamingItAtTheFirstCommitIsAccepted) {
  ScriptedRunner runner = NewTargetRunner();
  runner.test_results[kFirstSha] = Exit(
      1, "ERROR: dcfs/BUILD.bazel:9:8: //dcfs:new_test: missing input file\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_EQ(report.at_first.outcome, Outcome::kBuildFailed);
}

TEST(CheckTest, ASliceWithAStarlarkTestFileSaysItsCasesAreUnknown) {
  // dcfs/foo_test.cc, which //dcfs:foo_b_test also compiles, passes there
  // beside the Starlark file.
  ScriptedRunner runner = BzlRunner();
  runner.answers[DiffTree()] = Exit(0,
                                    "A\tdcfs/foo_test.bzl\n"
                                    "A\tdcfs/foo_test.cc\n"
                                    "M\tdcfs/BUILD.bazel\n");
  runner.graph.push_back(TestRule("//dcfs:foo_b_test", {"//dcfs:foo_test.cc"}));
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_analysis_test       FAILED in 1s\n"
           "//dcfs:foo_b_test              PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              Contains(Unknown("the slice changes a Starlark test file")));
}

constexpr int kNewTargetLine = 40;  // past old_test's statement

// Bazel reports a missing input of a new target at its place in the BUILD file
// (BUILD.bazel:LINE:COLUMN), by the runfiles' path and by files it names with
// labels that are none of the slice's files, as the first commit of a slice
// that misplaces its data files does.
TEST(CheckTest, ABuildErrorAtTheLinesOfANewTargetNamesTheTarget) {
  ScriptedRunner runner = NewTargetRunner();
  ScriptBuildFile(runner, kFirstSha, "dcfs",
                  {OldTest(), NewTest("new_test", kNewTargetLine)});
  runner.test_results[kFirstSha] = Exit(
      1, absl::StrCat("ERROR: /ws/dcfs/BUILD.bazel:", kNewTargetLine + 1,
                      ":8: RunfilesTree dcfs/new_test.runfiles failed: "
                      "missing input file '//dcfs:elsewhere/new_case.cfg'\n"));
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
}

TEST(CheckTest, ABuildErrorAtAnotherLineOfTheBuildFileIsRefused) {
  ScriptedRunner runner = NewTargetRunner();
  ScriptBuildFile(runner, kFirstSha, "dcfs",
                  {OldTest(), NewTest("new_test", kNewTargetLine)});
  runner.test_results[kFirstSha] = Exit(
      1,
      "ERROR: /ws/dcfs/BUILD.bazel:4:8: RunfilesTree dcfs/old_test.runfiles "
      "failed: missing input file '//dcfs:other'\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, Contains(HasSubstr("name no test file")));
}

// A trace-writing helper, tagged manual, that a trace test runs as its `test`:
// it reads the new data file, but is no test of the slice (and fails if run
// alone). Without the skip it would be an owner.
TEST(CheckTest, AManualHelperThatReadsANewFileIsNotAnOwner) {
  ScriptedRunner runner = NewTargetRunner();
  FileRule helper = NewTest("helper");
  helper.kind = "py_test";
  helper.others.emplace_back("tags", "[\"manual\"]", "[manual]");
  ScriptBuildFile(runner, kFirstSha, "dcfs", {OldTest(), NewTest(), helper});
  // The last stage runs the owners only: the helper is not among them.
  runner.test_results[kLastSha] =
      Exit(0, "//dcfs:new_test                PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:new_test"));
}

// A manual target whose srcs name a test source of the slice is a real owner:
// it must fail at the first commit, not be skipped.
TEST(CheckTest, AManualTargetWhoseSrcsNameASliceTestSourceIsAnOwner) {
  ScriptedRunner runner = NewTargetRunner();
  runner.answers[DiffTree()] = Exit(0,
                                    "A\tdcfs/testdata/new_case.cfg\n"
                                    "A\tdcfs/traces_test.py\n"
                                    "M\tdcfs/BUILD.bazel\n");
  FileRule traces = {.kind = "py_test",
                     .name = "traces_test",
                     .srcs = {{"traces_test.py"}},
                     .others = {{"tags", "[\"manual\"]", "[manual]"}},
                     .line = kNewTargetLine};
  ScriptBuildFile(runner, kFirstSha, "dcfs", {OldTest(), NewTest(), traces});
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:new_test                FAILED in 1s\n"
           "//dcfs:traces_test             PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(AllOf(HasSubstr("//dcfs:traces_test"),
                             HasSubstr("passed at the first commit"))));
}

// The skip is by the `tags` attribute as buildozer prints it, not by text in
// the statement: a test named "manual", or with a comment that says "manual",
// is a real owner, and one tagged with single quotes is a helper.
TEST(CheckTest, ATestNamedManualIsAnOwner) {
  ScriptedRunner runner = NewTargetRunner();
  ScriptBuildFile(runner, kFirstSha, "dcfs", {OldTest(), NewTest("manual")});
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:manual                  FAILED in 1s\n");
  runner.test_results[kLastSha] =
      Exit(0, "//dcfs:manual                  PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:manual"));
}

TEST(CheckTest, ATestWithACommentThatSaysManualIsAnOwner) {
  ScriptedRunner runner = NewTargetRunner();
  FileRule commented = NewTest();
  commented.comment = R"(# Not a "manual" helper.
)";
  ScriptBuildFile(runner, kFirstSha, "dcfs", {OldTest(), commented});
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:new_test"));
}

TEST(CheckTest, ATestWithOtherTagsThanManualIsAnOwner) {
  ScriptedRunner runner = NewTargetRunner();
  FileRule tagged = NewTest();
  tagged.others.emplace_back("tags", R"(["manual_not", "small"])",
                             "[manual_not small]");
  ScriptBuildFile(runner, kFirstSha, "dcfs", {OldTest(), tagged});
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:new_test"));
}

TEST(CheckTest, AHelperTaggedManualWithSingleQuotesIsNotAnOwner) {
  ScriptedRunner runner = NewTargetRunner();
  FileRule helper = NewTest("helper");
  helper.others.emplace_back("tags", "['manual']", "[manual]");
  ScriptBuildFile(runner, kFirstSha, "dcfs", {OldTest(), NewTest(), helper});
  runner.test_results[kLastSha] =
      Exit(0, "//dcfs:new_test                PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:new_test"));
}

// The only new test is a manual helper: no owner is left, whatever it says.
TEST(CheckTest, ASliceWhoseOnlyNewTestIsAManualHelperHasNoOwner) {
  ScriptedRunner runner = NewTargetRunner();
  FileRule helper = NewTest("helper");
  helper.others.emplace_back("tags", "[\"manual\"]", "[manual]");
  ScriptBuildFile(runner, kFirstSha, "dcfs", {OldTest(), helper});
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, ElementsAre(HasSubstr("no test target")));
}

// A new target owns the test files its attributes name (srcs, data, a macro's
// `config`), not every new file beside it.
TEST(CheckTest, ANewTargetThatReadsNoChangedFileLeavesAnOrphanOwnerless) {
  ScriptedRunner runner = NewTargetRunner();
  runner.answers[DiffTree()] = Exit(0,
                                    "A\tdcfs/orphan_test.cc\n"
                                    "M\tdcfs/BUILD.bazel\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, ElementsAre(HasSubstr("no test target")));
}

// A new target is credited by the attributes that name files; the file in its
// `args` or `tags` is only mentioned, so a target that does no more owns
// nothing.
TEST(CheckTest, ANewTargetThatOnlyMentionsAFileInArgsOrTagsIsNoOwner) {
  for (const Attribute &mention : std::vector<Attribute>{
           {"args", "[\"testdata/new_case.cfg\"]", "[testdata/new_case.cfg]"},
           {"tags", "[\"testdata/new_case.cfg\"]",
            "[testdata/new_case.cfg]"}}) {
    ScriptedRunner runner = NewTargetRunner();
    ScriptBuildFile(
        runner, kFirstSha, "dcfs",
        {OldTest(),
         {.kind = "sh_test", .name = "new_test", .others = {mention}}});
    ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
    EXPECT_FALSE(report.Accepted()) << mention.name << FormatReport(report);
    EXPECT_THAT(report.reasons, ElementsAre(HasSubstr("no test target")))
        << mention.name;
  }
}

TEST(CheckTest, ANewTargetOwnsTheFileItsSrcsAndConfigNameByLabelOrPath) {
  for (const Attribute &reads : std::vector<Attribute>{
           {"srcs", "[\"testdata/new_case.cfg\"]", "[testdata/new_case.cfg]"},
           {"srcs", "[\"//dcfs:testdata/new_case.cfg\"]",
            "[//dcfs:testdata/new_case.cfg]"},
           {"data", "[\":testdata/new_case.cfg\"]", "[:testdata/new_case.cfg]"},
           {"config", "\"testdata/new_case.cfg\"", "testdata/new_case.cfg"}}) {
    ScriptedRunner runner = NewTargetRunner();
    ScriptBuildFile(
        runner, kFirstSha, "dcfs",
        {OldTest(),
         {.kind = "tlc_test", .name = "new_test", .others = {reads}}});
    ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
    EXPECT_TRUE(report.Accepted()) << reads.text << FormatReport(report);
    EXPECT_THAT(report.targets, ElementsAre("//dcfs:new_test"));
  }
}

// A new tla_trace_log_test at `line`, which reads dcfs/testdata/new_case.cfg as
// its trace by `log` (formal/trace.bzl), as formal/BUILD.bazel's trace tests
// do.
FileRule TraceTest(int line = kLaterSliceLine) {
  return {
      .kind = "tla_trace_log_test",
      .name = "new_test",
      .others = {{"log", "\"testdata/new_case.cfg\"", "testdata/new_case.cfg"}},
      .line = line};
}

TEST(CheckTest, ANewTraceTestOwnsTheFileItsLogNames) {
  ScriptedRunner runner = NewTargetRunner();
  ScriptBuildFile(runner, kFirstSha, "dcfs", {OldTest(), TraceTest()});
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:new_test"));
}

// ---- Calls buildozer cannot name ----------------------------------------
//
// dcfs/BUILD.bazel holds old_test (lines 10 to 12) and a list comprehension
// of tests, formal/BUILD.bazel's shape: its dict at kDictLine, its call from
// kSliceLine to kSliceLine + kSliceLines - 1, then its `for` clause and `]`.
// buildozer lists the call among the calls but not among the rules (its name
// is `"t_%s" % case`), so the rules it makes are not named by it: when the
// first commit changes code outside the named statements, the check asks
// Bazel's evaluation of the file for them (`bazel query --output=build`).
constexpr int kDictLine = kSliceLine - 3;

FileCall TraceCall() {
  return {.kind = "tla_trace_log_test", .line = kSliceLine};
}

// The hunk that adds TraceTest() with its comment, above it.
std::string TraceTestHunk() {
  return Hunk(
      kLaterSliceLine - 1,
      {"# A new trace test.", "tla_trace_log_test(", "    name = \"new_test\",",
       "    log = \"testdata/new_case.cfg\",", ")"});
}

// A slice that adds dcfs/testdata/new_case.cfg, which main's old_test reads
// (old_test fails at the first commit and passes at the last), in a package
// whose BUILD file has the comprehension at both commits.
ScriptedRunner ComprehensionRunner() {
  ScriptedRunner r = NewTargetRunner();
  r.graph = {TestRule("//dcfs:old_test", {}, {"//dcfs:testdata/new_case.cfg"})};
  ScriptBuildFile(r, kParentSha, "dcfs", {OldTest()}, {TraceCall()});
  ScriptBuildFile(r, kFirstSha, "dcfs", {OldTest()}, {TraceCall()});
  r.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:old_test                FAILED in 1s\n");
  r.test_results[kLastSha] =
      Exit(0, "//dcfs:old_test                PASSED in 1s\n");
  return r;
}

// The command that evaluates the rules of dcfs/BUILD.bazel.
constexpr char kQueryDcfs[] =
    "bazel query --output=build --noshow_progress kind(rule, //dcfs:*)";
// The column Bazel gives the calls of the scripted BUILD files (chosen).
constexpr int kCallColumn = 5;

// A rule as `bazel query --output=build` prints it: as Bazel evaluated the
// BUILD file, so each rule a comprehension or a macro makes is one of its own.
struct QueriedRule {
  std::string kind;
  std::string name;
  std::vector<std::string> attributes;  // `attribute = value`, as printed
  int line = kSliceLine;  // where the call that made it starts in the file
  std::string generator;  // the macro call that made it; empty: none
};

// The query's output for `rules`, after a line of Bazel's own (the runner
// gives standard output and standard error together). Each rule is preceded by
// where it was made, and followed by the stack of the call that made it.
std::string QueryOutput(const std::vector<QueriedRule> &rules) {
  std::string text = "Loading: 0 packages loaded\n";
  for (const QueriedRule &rule : rules) {
    std::string at =
        absl::StrCat("dcfs/BUILD.bazel:", rule.line, ":", kCallColumn);
    absl::StrAppend(&text, "# /ws/", at, "\n", rule.kind, "(\n  name = \"",
                    rule.name, "\",\n");
    if (!rule.generator.empty()) {
      absl::StrAppend(&text, "  generator_name = \"", rule.generator,
                      "\",\n  generator_function = \"qemu_cc_test\",\n"
                      "  generator_location = \"",
                      at, "\",\n");
    }
    for (const std::string &attribute : rule.attributes) {
      absl::StrAppend(&text, "  ", attribute, ",\n");
    }
    absl::StrAppend(&text, ")\n# Rule ", rule.name,
                    " instantiated at (most recent call last):\n#   /ws/", at,
                    " in <toplevel>\n\n");
  }
  return text;
}

// Scripts the query of dcfs's rules while `sha` is checked out.
void ScriptQuery(ScriptedRunner &runner, std::string_view sha,
                 const std::vector<QueriedRule> &rules) {
  runner.query_at_head[absl::StrCat(sha, "|", kQueryDcfs)] =
      Exit(0, QueryOutput(rules));
}

// old_test as Bazel evaluates it.
QueriedRule QueriedOldTest(int line = kDefaultStartLine) {
  return {.kind = "sh_test", .name = "old_test", .line = line};
}

// A genrule of a comprehension, as dcfs/BUILD.bazel makes its initramfs
// images: `cmd` stands for whatever the edit changes.
QueriedRule LoopGenrule(std::string name, std::string_view cmd,
                        bool testonly = false, int line = kSliceLine) {
  QueriedRule rule = {.kind = "genrule", .name = std::move(name), .line = line};
  if (testonly) rule.attributes.emplace_back("testonly = True");
  rule.attributes.push_back(absl::StrCat("cmd = \"", cmd, "\""));
  return rule;
}

// The rules a test macro (qemu_cc_test's shape) makes for case `c` of a
// comprehension: the test x_c, which reads the slice's data file, and its
// testonly binary.
std::vector<QueriedRule> MacroRules(std::string_view c,
                                    std::string_view tags = "") {
  std::string name = absl::StrCat("x_", c);
  QueriedRule test = {
      .kind = "sh_test",
      .name = name,
      .attributes = {R"(data = ["//dcfs:testdata/new_case.cfg"])"},
      .generator = name};
  if (!tags.empty()) test.attributes.push_back(absl::StrCat("tags = ", tags));
  return {test,
          {.kind = "cc_binary",
           .name = absl::StrCat(name, "_bin"),
           .attributes = {"testonly = True"},
           .generator = name}};
}

// A slice that adds dcfs/testdata/new_case.cfg, which old_test reads (it fails
// at the first commit and passes at the last), in a package whose BUILD file
// makes rules in a comprehension called at kSliceLine, at both commits. The
// first commit changes a line of the comprehension, which is code outside the
// named statements, so Bazel's evaluation of the file says which rules it
// changes; the tests script that evaluation.
ScriptedRunner LoopRunner(std::string_view kind = "genrule") {
  ScriptedRunner r = ComprehensionRunner();
  FileCall loop = {.kind = std::string(kind), .line = kSliceLine};
  ScriptBuildFile(r, kParentSha, "dcfs", {OldTest()}, {loop});
  ScriptBuildFile(r, kFirstSha, "dcfs", {OldTest()}, {loop});
  ScriptDcfsHunks(r, {ReplacedHunk(kSliceLine + 2, {"        cmd = \"x\","},
                                   {"        cmd = CMDS[g],"})});
  return r;
}

// The first commit changes how the comprehension makes g_a and not g_b: the
// evaluation marks g_a alone, which is no test and is refused.
TEST(CheckTest, AnEditInALoopMarksExactlyTheRulesWhoseDefinitionsChanged) {
  ScriptedRunner runner = LoopRunner();
  ScriptQuery(
      runner, kParentSha,
      {QueriedOldTest(), LoopGenrule("g_a", "x"), LoopGenrule("g_b", "x")});
  ScriptQuery(
      runner, kFirstSha,
      {QueriedOldTest(), LoopGenrule("g_a", "y"), LoopGenrule("g_b", "x")});
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              ElementsAre("//dcfs:g_a (genrule) is changed and is neither a "
                          "test nor testonly"));
  EXPECT_EQ(LastCheckout(runner), "git checkout -q step-x");
}

// The shape of a test binary added to the shared initramfs: a file added to
// the srcs of the testonly genrules of a comprehension. They may change in a
// tests-only commit, so the slice is judged by its tests.
TEST(CheckTest, AnEditOfTheTestonlyRulesOfALoopIsJudged) {
  ScriptedRunner runner = LoopRunner();
  ScriptQuery(runner, kParentSha,
              {QueriedOldTest(), LoopGenrule("g_a", "x", true),
               LoopGenrule("g_b", "x", true)});
  ScriptQuery(runner, kFirstSha,
              {QueriedOldTest(), LoopGenrule("g_a", "y", true),
               LoopGenrule("g_b", "y", true)});
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:old_test"));
}

// A load added at line 1 is code outside the named statements, and moves
// every rule a line down: their definitions are otherwise the same, so none is
// marked.
TEST(CheckTest, ALineShiftAloneMarksNoRuleOfALoop) {
  ScriptedRunner runner = LoopRunner();
  FileCall loop = {.kind = "genrule", .line = kSliceLine + 1};
  ScriptBuildFile(
      runner, kFirstSha, "dcfs",
      {{.kind = "sh_test", .name = "old_test", .line = kDefaultStartLine + 1}},
      {loop});
  ScriptDcfsHunks(
      runner,
      {Hunk(1, {R"(load("//formal:trace.bzl", "tla_trace_log_test"))"})});
  ScriptQuery(
      runner, kParentSha,
      {QueriedOldTest(), LoopGenrule("g_a", "x"), LoopGenrule("g_b", "x")});
  ScriptQuery(runner, kFirstSha,
              {QueriedOldTest(kDefaultStartLine + 1),
               LoopGenrule("g_a", "x", false, kSliceLine + 1),
               LoopGenrule("g_b", "x", false, kSliceLine + 1)});
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:old_test"));
}

// A comprehension of a test macro gains the case c: the evaluation has the
// macro's new rules, so its new test x_c, which reads the slice's data file,
// is an owner (main's graph lacks it) and fails first; its new binary is
// testonly.
ScriptedRunner NewMacroCaseRunner(std::string_view tags = "") {
  ScriptedRunner runner = LoopRunner("qemu_cc_test");
  ScriptDcfsHunks(runner, {ReplacedHunk(kDictLine, {R"(CASES = ["a"])"},
                                        {R"(CASES = ["a", "c"])"})});
  std::vector<QueriedRule> parent = {QueriedOldTest()};
  absl::c_move(MacroRules("a"), std::back_inserter(parent));
  std::vector<QueriedRule> first = parent;
  absl::c_move(MacroRules("c", tags), std::back_inserter(first));
  ScriptQuery(runner, kParentSha, parent);
  ScriptQuery(runner, kFirstSha, first);
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:old_test                FAILED in 1s\n"
           "//dcfs:x_c                     FAILED in 1s\n");
  runner.test_results[kLastSha] =
      Exit(0,
           "//dcfs:old_test                PASSED in 1s\n"
           "//dcfs:x_c                     PASSED in 1s\n");
  return runner;
}

TEST(CheckTest, ANewRuleAMacroMakesInALoopIsMarked) {
  ScriptedRunner runner = NewMacroCaseRunner();
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:old_test", "//dcfs:x_c"));
}

// Where a pass would credit it, the comprehension's new test must fail first.
TEST(CheckTest, ANewTestOfALoopThatPassesAtTheFirstCommitIsRefused) {
  ScriptedRunner runner = NewMacroCaseRunner();
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:old_test                FAILED in 1s\n"
           "//dcfs:x_c                     PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              Contains("//dcfs:x_c passed at the first commit, though the "
                       "slice adds it (it must fail there)"));
}

// Bazel reports a new test of a comprehension that does not build at the line
// of the comprehension's call.
TEST(CheckTest, ABuildErrorAtTheCallOfALoopNamesItsNewTest) {
  ScriptedRunner runner = NewMacroCaseRunner();
  runner.test_results[kFirstSha] =
      Exit(1, absl::StrCat("ERROR: /ws/dcfs/BUILD.bazel:", kSliceLine + 1,
                           ":8: RunfilesTree dcfs/x_c.runfiles failed: "
                           "missing input file '//dcfs:elsewhere'\n"));
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
}

// A new helper of a comprehension tagged manual is run by another target, so
// it is no owner, though it reads the slice's data file.
TEST(CheckTest, ANewManualHelperOfALoopIsNoOwner) {
  ScriptedRunner runner = NewMacroCaseRunner(R"(["manual"])");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:old_test"));
}

// A rule the comprehension no longer makes is removed, and is refused if it is
// no test.
TEST(CheckTest, AProductionRuleALoopNoLongerMakesIsRefused) {
  ScriptedRunner runner = LoopRunner();
  ScriptQuery(
      runner, kParentSha,
      {QueriedOldTest(), LoopGenrule("g_a", "x"), LoopGenrule("g_b", "x")});
  ScriptQuery(runner, kFirstSha, {QueriedOldTest(), LoopGenrule("g_a", "x")});
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              ElementsAre("//dcfs:g_b (genrule) is removed and is neither a "
                          "test nor testonly"));
}

// A loop that turns x from a test into a binary with the same attributes
// changes it: the kind is part of the definition.
TEST(CheckTest, AKindChangedByALoopIsAChange) {
  ScriptedRunner runner = LoopRunner();
  ScriptQuery(runner, kParentSha,
              {QueriedOldTest(), {.kind = "sh_test", .name = "x"}});
  ScriptQuery(runner, kFirstSha,
              {QueriedOldTest(), {.kind = "sh_binary", .name = "x"}});
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              ElementsAre("//dcfs:x (sh_binary) is changed and is neither a "
                          "test nor testonly"));
}

// The first commit removes the testonly statement x and the loop now makes a
// production x: at the first commit no statement names x, so its evaluation
// judges it, as new against the parent's rules that no statement made.
TEST(CheckTest, ARuleALoopMakesInPlaceOfARemovedStatementIsJudged) {
  ScriptedRunner runner = LoopRunner();
  FileCall loop = {.kind = "genrule", .line = kSliceLine};
  ScriptBuildFile(runner, kParentSha, "dcfs",
                  {OldTest(),
                   {.kind = "genrule",
                    .name = "x",
                    .testonly = "True",
                    .line = kLaterSliceLine}},
                  {loop});
  ScriptQuery(runner, kParentSha,
              {QueriedOldTest(), LoopGenrule("x", "x", true, kLaterSliceLine)});
  ScriptQuery(runner, kFirstSha, {QueriedOldTest(), LoopGenrule("x", "x")});
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              ElementsAre("//dcfs:x (genrule) is new and is neither a test "
                          "nor testonly"));
}

// A loop's names change from g_%s to h_%s: the old rule is removed and the
// new one added, and both are judged.
TEST(CheckTest, ARenameInALoopRemovesOneRuleAndAddsAnother) {
  ScriptedRunner runner = LoopRunner();
  ScriptQuery(runner, kParentSha, {QueriedOldTest(), LoopGenrule("g_a", "x")});
  ScriptQuery(runner, kFirstSha, {QueriedOldTest(), LoopGenrule("h_a", "x")});
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              ElementsAre("//dcfs:g_a (genrule) is removed and is neither a "
                          "test nor testonly",
                          "//dcfs:h_a (genrule) is new and is neither a test "
                          "nor testonly"));
}

// The rules of a named statement (old_test, and those of the macro call x)
// are judged by the statement's text, which did not change, though their
// evaluation did (a .bzl the file loads changed): the evaluation judges only
// what no named statement makes.
TEST(CheckTest, TheEvaluatedRulesOfANamedStatementAreLeftToItsText) {
  ScriptedRunner runner = LoopRunner();
  ScriptQuery(runner, kParentSha, {QueriedOldTest(), LoopGenrule("g_a", "x")});
  QueriedRule old_test = QueriedOldTest();
  old_test.attributes.emplace_back("size = \"large\"");
  ScriptQuery(runner, kFirstSha,
              {old_test,
               {.kind = "cc_binary", .name = "x_bin", .generator = "old_test"},
               LoopGenrule("g_a", "x")});
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
}

// A BUILD file the first commit adds with a comprehension has no parent to
// query: every rule it makes is new.
TEST(CheckTest, ANewBuildFileWithALoopIsEvaluatedAtTheFirstCommitAlone) {
  ScriptedRunner runner = LoopRunner();
  runner.answers[absl::StrCat("git cat-file -e ", kParentSha,
                              ":dcfs/BUILD.bazel")] = Exit(kGitFatal, "");
  ScriptQuery(runner, kFirstSha, {QueriedOldTest(), LoopGenrule("g_a", "x")});
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              ElementsAre("//dcfs:g_a (genrule) is new and is neither a test "
                          "nor testonly"));
  EXPECT_EQ(absl::c_count(runner.calls, kQueryDcfs), 1);
}

// A package that Bazel cannot load at either commit has no evaluation: no
// verdict, and the branch is restored.
TEST(CheckErrorsTest, AQueryOfALoopThatFailsIsNoVerdict) {
  for (std::string_view sha : {kParentSha, kFirstSha}) {
    ScriptedRunner runner = LoopRunner();
    ScriptQuery(runner, kParentSha, {QueriedOldTest()});
    ScriptQuery(runner, kFirstSha, {QueriedOldTest()});
    runner.query_at_head[absl::StrCat(sha, "|", kQueryDcfs)] =
        Exit(1, "ERROR: no such package 'dcfs'\n");
    EXPECT_THAT(
        Check(runner, OptionsOf(runner)),
        StatusIs(absl::StatusCode::kInternal, HasSubstr("no such package")))
        << sha;
    EXPECT_EQ(LastCheckout(runner), "git checkout -q step-x");
  }
}

// An output whose rules cannot be read is no evaluation: a rule that does not
// end, a line of it that is no attribute, a rule with no name.
TEST(CheckErrorsTest, AQueryOutputThatCannotBeReadIsNoVerdict) {
  for (std::string_view output :
       {"genrule(\n  name = \"g\",\n", "genrule(\nname = \"g\",\n)\n",
        "genrule(\n  cmd = \"x\",\n)\n"}) {
    ScriptedRunner runner = LoopRunner();
    ScriptQuery(runner, kParentSha, {QueriedOldTest()});
    runner.query_at_head[absl::StrCat(kFirstSha, "|", kQueryDcfs)] =
        Exit(0, std::string(output));
    EXPECT_THAT(Check(runner, OptionsOf(runner)),
                StatusIs(absl::StatusCode::kInternal,
                         HasSubstr("unreadable output of bazel query")))
        << output;
  }
}

// The shape that has a verdict: each new test a call at the top level with a
// literal name, and the comprehension left as it is. A line replaced inside
// old_test (lines 10 to 12 at both commits) is inside a rule too.
TEST(CheckTest, ANewTestBesideAnUnchangedComprehensionIsJudged) {
  ScriptedRunner runner = ComprehensionRunner();
  runner.graph = {TestRule("//dcfs:old_test")};
  ScriptBuildFile(runner, kFirstSha, "dcfs", {OldTest(), TraceTest()},
                  {TraceCall()});
  ScriptDcfsHunks(runner, {ReplacedHunk(kInsideLine, {"    size = \"small\","},
                                        {"    size = \"medium\","}),
                           TraceTestHunk()});
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:new_test                FAILED in 1s\n");
  runner.test_results[kLastSha] =
      Exit(0, "//dcfs:new_test                PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:new_test"));
}

// A code line outside the named statements may add, change or remove the

// A named rule and a comprehension on one line (kSliceLine), at both commits:
// a change to the comprehension's list lies in the rule's lines too, but may
// change the comprehension's rules, so the file is evaluated: the new c is a
// test that reads nothing of the slice.
TEST(CheckTest, ACodeLineOfAnUnnamedCallOnTheLineOfARuleIsEvaluated) {
  ScriptedRunner runner = ComprehensionRunner();
  FileRule bar = {
      .kind = "bar_test", .name = "b", .line = kSliceLine, .lines = 1};
  FileCall foo = {.kind = "foo_test", .line = kSliceLine, .lines = 1};
  ScriptBuildFile(runner, kParentSha, "dcfs", {OldTest(), bar}, {foo});
  ScriptBuildFile(runner, kFirstSha, "dcfs", {OldTest(), bar}, {foo});
  ScriptDcfsHunks(runner,
                  {ReplacedHunk(kSliceLine,
                                {R"([foo_test(name = n) for n in ["a"]]; )"
                                 R"(bar_test(name = "b"))"},
                                {R"([foo_test(name = n) for n in ["a", "c"]]; )"
                                 R"(bar_test(name = "b"))"})});
  ScriptQuery(runner, kParentSha,
              {QueriedOldTest(), {.kind = "foo_test", .name = "a"}});
  ScriptQuery(runner, kFirstSha,
              {QueriedOldTest(),
               {.kind = "foo_test", .name = "a"},
               {.kind = "foo_test", .name = "c"}});
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:old_test"));
  EXPECT_THAT(runner.calls, Contains(kQueryDcfs));
}

// package, exports_files, glob and select make no rules, so beside them a code
// line outside the named statements changes none. Where they are does not
// matter: all are on line 1 here.
TEST(CheckTest, CallsThatMakeNoRulesHideNone) {
  ScriptedRunner runner = NewTargetRunner();
  std::vector<FileCall> calls;
  for (std::string_view kind : {"package", "exports_files", "glob", "select"}) {
    calls.push_back({.kind = std::string(kind), .line = 1, .lines = 1});
  }
  ScriptBuildFile(runner, kParentSha, "dcfs", {OldTest()}, calls);
  ScriptBuildFile(runner, kFirstSha, "dcfs",
                  {OldTest(), NewTest("new_test", kLaterSliceLine)}, calls);
  ScriptDcfsHunks(runner,
                  {Hunk(kDictLine, {"EXTRA = [\"a\"]"}), TraceTestHunk()});
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:new_test"));
}

TEST(CheckErrorsTest, AListingOfCallsThatCannotBeReadIsNoVerdict) {
  for (std::string_view listing :
       {"tla_trace_log_test 20\n", "tla_trace_log_test twenty 24\n",
        "tla_trace_log_test 20 y\n", " 20\n"}) {
    ScriptedRunner runner = HappyRunner();
    runner.query_at_head[absl::StrCat(kFirstSha, "|", CallsLine("dcfs"))] =
        Exit(0, std::string(listing));
    EXPECT_THAT(
        Check(runner, OptionsOf(runner)),
        StatusIs(absl::StatusCode::kInternal, HasSubstr("unreadable line")))
        << listing;
  }
}

// A hunk whose lines are not known could hold a code line outside the rules.
TEST(CheckErrorsTest, AHunkHeaderThatCannotBeReadIsNoVerdict) {
  for (std::string_view header : {"@@ -x +17,1 @@\n", "@@ 16,0 +17,1 @@\n",
                                  "@@ -16,0 @@\n", "@@ -16,0 +y,1 @@\n"}) {
    ScriptedRunner runner = ComprehensionRunner();
    ScriptDcfsHunks(runner, {absl::StrCat(header, "+EXTRA = 1\n")});
    EXPECT_THAT(
        Check(runner, OptionsOf(runner)),
        StatusIs(absl::StatusCode::kInternal, HasSubstr("unreadable hunk")))
        << header;
  }
}

TEST(CheckErrorsTest, AListingOfCallsThatFailsIsNoVerdict) {
  ScriptedRunner runner = HappyRunner();
  runner.query_at_head[absl::StrCat(kFirstSha, "|", CallsLine("dcfs"))] =
      Exit(2, "buildozer broke\n");
  EXPECT_THAT(
      Check(runner, OptionsOf(runner)),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("buildozer broke")));
  EXPECT_EQ(LastCheckout(runner), "git checkout -q step-x");
}

TEST(CheckTest, ImplicitTargetLabelsInNewTestsNameTheirPackagesBasename) {
  for (std::string_view package : {"testdata", "tools/testdata"}) {
    ScriptedRunner runner = NewTargetRunner();
    runner.answers[DiffTree()] = Exit(
        0,
        absl::StrCat("A\t", package, "/testdata", "\nM\tdcfs/BUILD.bazel\n"));
    runner.answers[absl::StrCat("git cat-file -e ", kFirstSha, ":", package,
                                "/BUILD.bazel")] = Exit(0);
    ScriptBuildFile(runner, kFirstSha, "dcfs",
                    {OldTest(),
                     {.kind = "sh_test",
                      .name = "new_test",
                      .others = {{"data", absl::StrCat("[\"//", package, "\"]"),
                                  absl::StrCat("[//", package, "]")}}}});
    ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
    EXPECT_TRUE(report.Accepted()) << FormatReport(report);
    EXPECT_THAT(report.targets, ElementsAre("//dcfs:new_test"));
  }
}

TEST(CheckTest, EmptyOrUnevaluatedFileAttributesNameNoFiles) {
  // buildozer prints strings without quotes and expressions as syntax.
  for (std::string_view printed : {"", "glob([\"a\"]) + []"}) {
    ScriptedRunner runner = NewTargetRunner();
    ScriptBuildFile(
        runner, kFirstSha, "dcfs",
        {OldTest(),
         {.kind = "tlc_test",
          .name = "new_test",
          .others = {{"config", printed.empty() ? "\"\"" : std::string(printed),
                      std::string(printed)}}}});
    ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
    EXPECT_THAT(report.reasons, ElementsAre(HasSubstr("no test target")));
  }
}

TEST(CheckTest, UnevaluatedTagsDoNotProveThatANewTestIsManual) {
  ScriptedRunner runner = NewTargetRunner();
  FileRule added = NewTest();
  added.others.emplace_back("tags", "TAGS", "TAGS");
  ScriptBuildFile(runner, kFirstSha, "dcfs", {OldTest(), added});
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:new_test"));
}

TEST(CheckErrorsTest, ANewTestsAttributeThatCannotBePrintedIsNoVerdict) {
  ScriptedRunner runner = NewTargetRunner();
  runner.query_at_head[absl::StrCat(kFirstSha,
                                    "|buildozer print data //dcfs:new_test")] =
      Exit(2, "print failed");
  EXPECT_THAT(Check(runner, OptionsOf(runner)),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("print failed")));
  EXPECT_EQ(LastCheckout(runner), "git checkout -q step-x");
}

TEST(CheckTest, ANewTestAtTheRepositoryRootOwnsItsSource) {
  ScriptedRunner runner = NewTargetRunner();
  runner.answers[DiffTree()] = Exit(0, "A\tx_test.cc\nM\tBUILD.bazel\n");
  runner.answers[absl::StrCat("git cat-file -e ", kFirstSha, ":BUILD.bazel")] =
      Exit(0);
  runner.answers[absl::StrCat("git cat-file -e ", kParentSha, ":BUILD.bazel")] =
      Exit(0);
  ScriptBuildFile(runner, kParentSha, "", {});
  ScriptBuildFile(
      runner, kFirstSha, "",
      {{.kind = "cc_test", .name = "new_test", .srcs = {{"x_test.cc"}}}});
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//:new_test FAILED in 1s\n");
  runner.test_results[kLastSha] = Exit(0, "//:new_test PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets, ElementsAre("//:new_test"));
}

TEST(CheckTest, ANewTestThatPassedIsNotCreditedForAnotherTargetsBuildError) {
  ScriptedRunner runner = NewTargetRunner();
  runner.test_results[kFirstSha] =
      Exit(1,
           "ERROR: dcfs/testdata/new_case.cfg: missing input\n"
           "//dcfs:new_test PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("passed at the first commit")));
}

TEST(CheckErrorsTest, GitToplevelFailureAfterABuildErrorIsNoVerdict) {
  ScriptedRunner runner = NewTargetRunner();
  runner.test_results[kFirstSha] =
      Exit(1, "ERROR: dcfs/testdata/new_case.cfg: missing input\n");
  runner.answers["git rev-parse --show-toplevel"] =
      Exit(kGitFatal, "lost repository");
  EXPECT_THAT(
      Check(runner, OptionsOf(runner)),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("lost repository")));
  EXPECT_EQ(LastCheckout(runner), "git checkout -q step-x");
}

// The new target is not in main's graph, so the Starlark slice's loaders do
// not list it: it is an owner all the same, and is run.
TEST(CheckTest, AStarlarkSliceRunsItsNewTargetMainsGraphLacks) {
  ScriptedRunner runner = BzlRunner();
  runner.graph = TestsNamed("//dcfs:old_test\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets,
              ElementsAre("//dcfs:foo_analysis_test", "//dcfs:old_test"));
}

// Two new targets read the new file; one fails first, the other did not.
ScriptedRunner TwoNewTargetsRunner() {
  ScriptedRunner r = NewTargetRunner();
  ScriptBuildFile(
      r, kFirstSha, "dcfs",
      {OldTest(), NewTest(), NewTest("second_test", kNewTargetLine)});
  r.test_results[kLastSha] =
      Exit(0,
           "//dcfs:new_test                PASSED in 1s\n"
           "//dcfs:second_test             PASSED in 1s\n");
  return r;
}

TEST(CheckTest, ANewTargetThatTimedOutIsRefusedWhileAnotherNewOneFailed) {
  ScriptedRunner runner = TwoNewTargetsRunner();
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:new_test                FAILED in 1s\n"
           "//dcfs:second_test             TIMEOUT in 60.0s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("//dcfs:second_test did not fail at the "
                                    "first commit")));
}

TEST(CheckTest, NewTargetsWithNoStatusOrNotRunAreRefusedByName) {
  ScriptedRunner runner = TwoNewTargetsRunner();
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:new_test                FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report not_run, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(not_run.reasons,
              ElementsAre(HasSubstr("//dcfs:second_test did not fail")));
  ScriptedRunner other = TwoNewTargetsRunner();
  other.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:new_test                FAILED in 1s\n"
           "//dcfs:second_test             NO STATUS\n");
  ASSERT_OK_AND_ASSIGN(Report no_status, Check(other, OptionsOf(other)));
  EXPECT_THAT(no_status.reasons,
              ElementsAre(HasSubstr("//dcfs:second_test did not fail")));
}

// A build error that names a file only a sibling target reads is no failure of
// a target that did not run.
TEST(CheckTest, ABuildErrorNamingASiblingsFileDoesNotFailATargetThatDidNotRun) {
  ScriptedRunner runner = TwoNewTargetsRunner();
  runner.answers[DiffTree()] = Exit(0,
                                    "A\tdcfs/testdata/new_case.cfg\n"
                                    "A\tdcfs/testdata/other.cfg\n"
                                    "M\tdcfs/BUILD.bazel\n");
  FileRule second = NewTest("second_test", kNewTargetLine);
  second.others = {
      {"data", "[\"testdata/other.cfg\"]", "[testdata/other.cfg]"}};
  ScriptBuildFile(runner, kFirstSha, "dcfs", {OldTest(), NewTest(), second});
  runner.test_results[kFirstSha] =
      Exit(1, "ERROR: dcfs/testdata/other.cfg: missing input file\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("//dcfs:new_test did not fail")));
  EXPECT_THAT(report.reasons,
              Not(Contains(HasSubstr("//dcfs:second_test did not fail"))));
}

TEST(CheckTest, ANewTargetThatFailedToBuildAmongRunTestsIsRefused) {
  ScriptedRunner runner = TwoNewTargetsRunner();
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:new_test                FAILED in 1s\n"
           "//dcfs:second_test             FAILED TO BUILD\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("//dcfs:second_test did not fail")));
}

// A build error that names the new target (by label, or by its lines of the
// BUILD file) is a failure of that target; one that names only another target
// of the slice is not.
TEST(CheckTest, ABuildErrorNamingTheTargetAcceptsItAndNamingNothingRefusesIt) {
  ScriptedRunner named = TwoNewTargetsRunner();
  named.test_results[kFirstSha] = Exit(
      1,
      "ERROR: dcfs/BUILD.bazel:9:8: //dcfs:new_test: missing input file\n"
      "ERROR: dcfs/BUILD.bazel:9:8: //dcfs:second_test: missing input file\n");
  ASSERT_OK_AND_ASSIGN(Report accepted, Check(named, OptionsOf(named)));
  EXPECT_TRUE(accepted.Accepted()) << FormatReport(accepted);
  ScriptedRunner unnamed = TwoNewTargetsRunner();
  unnamed.test_results[kFirstSha] =
      Exit(1, "ERROR: /elsewhere: no such tool\n");
  ASSERT_OK_AND_ASSIGN(Report refused, Check(unnamed, OptionsOf(unnamed)));
  EXPECT_FALSE(refused.Accepted());
}

// Where Bazel reports a line is the absolute path of the BUILD file: the same
// line of another package's BUILD file is not the new target's.
TEST(CheckTest, ABuildErrorAtTheSameLineOfAnotherPackagesBuildFileIsRefused) {
  ScriptedRunner runner = NewTargetRunner();
  ScriptBuildFile(runner, kFirstSha, "dcfs",
                  {OldTest(), NewTest("new_test", kNewTargetLine)});
  runner.test_results[kFirstSha] = Exit(
      1, absl::StrCat("ERROR: /ws/tools/dcfs/BUILD.bazel:", kNewTargetLine + 1,
                      ":8: missing input file '//tools/dcfs:other'\n"));
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, Contains(HasSubstr("name no test file")));
}

TEST(CheckTest, ATestFileNoTargetReadsStaysOwnerlessBesideOtherBuildChanges) {
  // The package's BUILD file changed, but adds no test target.
  ScriptedRunner runner = NewTargetRunner();
  ScriptBuildFile(runner, kFirstSha, "dcfs", {OldTest()});
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, ElementsAre(HasSubstr("no test target")));
}

TEST(CheckTest, AStarlarkTestSliceWhoseNewTestFailsFirstIsAccepted) {
  ScriptedRunner runner = BzlRunner();
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets,
              ElementsAre("//dcfs:foo_analysis_test", "//dcfs:old_test"));
  // old_test loads the file but is not the slice's: it runs at the last only.
  EXPECT_THAT(
      BazelTests(runner),
      ElementsAre(TestLine("//dcfs:foo_analysis_test"),
                  TestLine("//dcfs:foo_analysis_test //dcfs:old_test")));
  EXPECT_THAT(report.at_first.failing, ElementsAre("//dcfs:foo_analysis_test"));
  EXPECT_EQ(LastCheckout(runner), "git checkout -q step-x");
}

TEST(CheckTest, ASkippedOwnerOfAStarlarkSliceIsDroppedFromTheTargets) {
  ScriptedRunner runner = BzlRunner();
  runner.test_results[kFirstSha] =
      Exit(1, IncompatibleNotice("//dcfs:old_test") +
                  "//dcfs:foo_analysis_test       FAILED in 1s\n");
  runner.test_results[kLastSha] =
      Exit(0, "//dcfs:foo_analysis_test       PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:foo_analysis_test"));
  EXPECT_THAT(report.at_first.skipped, ElementsAre("//dcfs:old_test"));
}

// The slice changes the statement of the existing //dcfs:foo_analysis_test,
// which its Starlark test file's package loads: the test is the slice's own
// though it is no added target.
TEST(CheckTest, ASkippedChangedTestOfAStarlarkSliceIsRefusedNamingIt) {
  ScriptedRunner runner = BzlRunner();
  FileRule before = FooAnalysisTest();
  FileRule after = FooAnalysisTest();
  before.comment = "# before\n";
  after.comment = "# after\n";
  ScriptDcfsRules(runner, {OldTest(), before}, {OldTest(), after});
  runner.test_results[kFirstSha] =
      Exit(1, IncompatibleNotice("//dcfs:foo_analysis_test") +
                  "//dcfs:old_test                PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(AllOf(HasSubstr("//dcfs:foo_analysis_test"),
                             HasSubstr("run it under its config"))));
}

TEST(CheckTest, AStarlarkTestFileIsOwnedByTheTestsOfEveryPackageLoadingIt) {
  // The BUILD files that load it, directly or through another .bzl, name the
  // packages; the graph has no edge from a .bzl file, which is no target.
  ScriptedRunner runner = BzlRunner();
  ScriptLoads(runner, {"dcfs/foo_test.bzl"}, {"dcfs", "test/qemu"});
  runner.graph = TestsNamed("//dcfs:foo_analysis_test\n//test/qemu:q_test\n");
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_analysis_test       FAILED in 1s\n"
           "//test/qemu:q_test             PASSED in 1s\n");
  runner.test_results[kLastSha] = Exit(0, "//test/qemu:q_test PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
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
  // A package that loads both is named once.
  ScriptLoads(runner, {"dcfs/foo_test.bzl", "dcfs/bar_test.bzl"}, {"dcfs"});
  runner.graph = {TestRule("//dcfs:foo_test", {"//dcfs:foo_test.cc"}),
                  TestRule("//dcfs:foo_analysis_test")};
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_test                FAILED in 1s\n"
           "//dcfs:foo_analysis_test       FAILED in 1s\n");
  runner.test_results[kLastSha] = Exit(0, "//dcfs:foo_test PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets,
              ElementsAre("//dcfs:foo_analysis_test", "//dcfs:foo_test"));
}

TEST(CheckTest, AnyStarlarkFileThatIsATestFileIsOwnedByItsLoaders) {
  // A .bzl under testonly/ is a test file, and no target, like a *_test.bzl.
  ScriptedRunner runner = BzlRunner();
  runner.answers[DiffTree()] = Exit(0,
                                    "A\tdcfs/testonly/helpers.bzl\n"
                                    "M\tdcfs/BUILD.bazel\n");
  ScriptLoads(runner, {"dcfs/testonly/helpers.bzl"}, {"dcfs"});
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets,
              ElementsAre("//dcfs:foo_analysis_test", "//dcfs:old_test"));
}

TEST(CheckTest, ABzlOnlyTestTreeChangeIsRefusedBeforeAnyBazelRun) {
  // A macro or helper of the test tree changes: no target holds a case it
  // adds, and no test lists it, so its loaders would show nothing at the
  // first commit.
  ScriptedRunner runner = BzlRunner();
  runner.answers[DiffTree()] = Exit(0, "M\tdcfs/foo_test.bzl\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, Contains(HasSubstr("Fixes-test:")));
  EXPECT_THAT(BazelTests(runner), IsEmpty());
  EXPECT_THAT(
      runner.Checkouts(),
      Not(Contains(absl::StrCat("git checkout -q --detach ", kLastSha))));
}

TEST(CheckTest, AStarlarkFileLoadedByNoPackageHasNoOwner) {
  ScriptedRunner runner = BzlRunner();
  ScriptLoads(runner, {"dcfs/foo_test.bzl"}, {});
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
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
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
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
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails at the first")));
}

TEST(CheckTest, ATestOfAPackageWhoseBuildFileDidNotChangeIsNotCredited) {
  // //test/qemu:foo_analysis_test has the name of a statement the slice adds,
  // in a package whose BUILD file the slice does not touch.
  ScriptedRunner runner = BzlRunner();
  ScriptLoads(runner, {"dcfs/foo_test.bzl"}, {"dcfs", "test/qemu"});
  runner.graph =
      TestsNamed("//dcfs:foo_analysis_test\n//test/qemu:foo_analysis_test\n");
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_analysis_test       PASSED in 1s\n"
           "//test/qemu:foo_analysis_test  FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails at the first")));
}

TEST(CheckTest, ATestWhoseNameOnlyBoundsAChangedStatementsNameIsNotCredited) {
  // `foo` is a prefix of the added `foo_bar` and a suffix of the added
  // `bar_foo`; it is neither.
  ScriptedRunner runner = BzlRunner();
  runner.graph = TestsNamed("//dcfs:foo\n//dcfs:foo_bar\n//dcfs:bar_foo\n");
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
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails at the first")));
}

// The slice edits the statement `x` of dcfs/BUILD.bazel (it makes tests named
// x_<case>, which buildozer cannot see), beside the statements `others`, which
// it leaves as they are (each one is at kLaterSliceLine or after).
void ScriptEditedX(ScriptedRunner &runner,
                   const std::vector<FileRule> &others) {
  std::vector<FileRule> parent = {
      {.kind = "x_test", .name = "x", .lines = kStatementLines}};
  std::vector<FileRule> first = {{.kind = "x_test",
                                  .name = "x",
                                  .others = {{"args", "[\"a\"]", "[a]"}},
                                  .lines = kEditedLines}};
  parent.insert(parent.end(), others.begin(), others.end());
  first.insert(first.end(), others.begin(), others.end());
  ScriptDcfsRules(runner, parent, first);
  ScriptDcfsHunks(runner, {Hunk(kInsideLine, 1)});
}

// The statement `x` that the slice changes makes the tests x_<case>, which
// buildozer cannot see, so a failure of one is credited to the statement (the
// old limit refused such a slice). The credit is for a failure only and one
// failure is enough: the generated tests that pass at the first commit are not
// the slice's and are not required to fail.
TEST(CheckTest, AFailureOfATestAMacroTheSliceTouchesGeneratesIsCredited) {
  ScriptedRunner runner = BzlRunner();
  runner.graph = TestsNamed("//dcfs:x_inner\n//dcfs:x_old\n");
  ScriptEditedX(runner, {});
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:x_inner                 FAILED in 1s\n"
           "//dcfs:x_old                   PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
}

TEST(CheckTest, ATestWhoseNameOnlyStartsLikeATouchedStatementIsNotCredited) {
  ScriptedRunner runner = BzlRunner();
  runner.graph = TestsNamed("//dcfs:xy_inner\n");
  ScriptEditedX(runner, {});
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:xy_inner                FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  // Nothing it touches is a test of the slice's, and no test lists a file it
  // changes: refused before any Bazel run, not judged at the first commit.
  EXPECT_THAT(report.reasons, Contains(HasSubstr("Fixes-test:")));
  EXPECT_THAT(BazelTests(runner), IsEmpty());
}

TEST(CheckTest, AStatementOfThePackageNamedLikeAGeneratedTestIsNotCredited) {
  // x_other is a statement of its own that the slice does not touch, red
  // already or broken by the test file: it is no test the macro of `x` makes.
  ScriptedRunner runner = BzlRunner();
  runner.graph = TestsNamed("//dcfs:x_other\n");
  ScriptEditedX(runner, {{.kind = "cc_test",
                          .name = "x_other",
                          .line = kLaterSliceLine,
                          .lines = kSliceLines}});
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:x_other                 FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  // Nothing it touches is a test of the slice's, and no test lists a file it
  // changes: refused before any Bazel run, not judged at the first commit.
  EXPECT_THAT(report.reasons, Contains(HasSubstr("Fixes-test:")));
  EXPECT_THAT(BazelTests(runner), IsEmpty());
}

TEST(CheckTest, ATestAnUntouchedMacroStatementMakesIsNotCreditedToATouchedOne) {
  // x_util is a statement the slice leaves alone and x_util_case a test it
  // makes: the longest statement it starts with is x_util, not the touched x.
  ScriptedRunner runner = BzlRunner();
  runner.graph = TestsNamed("//dcfs:x_util_case\n");
  ScriptEditedX(runner, {{.kind = "x_test",
                          .name = "x_util",
                          .line = kLaterSliceLine,
                          .lines = kSliceLines}});
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:x_util_case              FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  // Nothing it touches is a test of the slice's, and no test lists a file it
  // changes: refused before any Bazel run, not judged at the first commit.
  EXPECT_THAT(report.reasons, Contains(HasSubstr("Fixes-test:")));
  EXPECT_THAT(BazelTests(runner), IsEmpty());
}

TEST(CheckTest, AFailureOfAnExternalTargetIsNotCreditedToATouchedStatement) {
  // The label has no `//` prefix of its own (`@@dep//dcfs:x_inner`), and a
  // label without a `:` names no package and test.
  ScriptedRunner runner = BzlRunner();
  runner.graph = TestsNamed("//dcfs:x_inner\n");
  ScriptEditedX(runner, {});
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "@@dep//dcfs:x_inner            FAILED in 1s\n"
           "//dcfs                         FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails at the first")));
}

TEST(CheckTest, ATestWhoseNameDoesNotStartWithATouchedStatementIsNotCredited) {
  ScriptedRunner runner = BzlRunner();
  runner.graph = TestsNamed("//dcfs:y_inner\n");
  ScriptEditedX(runner, {});
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:y_inner                FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  // Nothing it touches is a test of the slice's, and no test lists a file it
  // changes: refused before any Bazel run, not judged at the first commit.
  EXPECT_THAT(report.reasons, Contains(HasSubstr("Fixes-test:")));
  EXPECT_THAT(BazelTests(runner), IsEmpty());
}

TEST(CheckTest, AFailureInAnotherPackageIsNotCreditedToATouchedStatement) {
  ScriptedRunner runner = BzlRunner();
  runner.graph = TestsNamed("//other:x_inner\n");
  ScriptEditedX(runner, {});
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//other:x_inner                FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test target owns the test files")));
}

TEST(CheckTest, AMacroTheSliceTouchesWhoseGeneratedTestsAllPassIsRefused) {
  ScriptedRunner runner = BzlRunner();
  runner.graph = TestsNamed("//dcfs:x_old\n");
  ScriptEditedX(runner, {});
  runner.test_results[kFirstSha] =
      Exit(0, "//dcfs:x_old                   PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("every test passed at the first commit")));
}

TEST(CheckTest, ABuildFileOfAPackageThatDoesNotLoadIsReviewedAtTheFirstCommit) {
  // The package does not load (the test file needs what the code adds);
  // buildozer reads the statements of the file, and the production library the
  // commit adds is judged, without asking Bazel.
  ScriptedRunner runner = BzlRunner();
  ScriptDcfsRules(
      runner, {OldTest()},
      {OldTest(), {.kind = "cc_library", .name = "helper"}, FooAnalysisTest()});
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, ElementsAre(HasSubstr("//dcfs:helper")));
  EXPECT_THAT(runner.calls, Not(Contains(StartsWith("bazel"))));
  EXPECT_EQ(LastCheckout(runner), "git checkout -q step-x");
}

TEST(CheckErrorsTest, ABuildFileThatBuildozerCannotParseIsNoVerdict) {
  ScriptedRunner runner = HappyRunner();
  runner.query_at_head[absl::StrCat(kFirstSha, "|", ListingLine("dcfs"))] =
      Exit(2, "dcfs/BUILD.bazel:3:1: syntax error\n");
  EXPECT_THAT(Check(runner, OptionsOf(runner)),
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
        Check(runner, OptionsOf(runner)),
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
  EXPECT_THAT(Check(runner, OptionsOf(runner)),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 2")));
}

TEST(CheckErrorsTest, GitGrepThatFailsOutrightIsNoVerdict) {
  ScriptedRunner runner = BzlRunner();
  runner.answers[kGrepLoads] = Exit(kGitFatal, "fatal: not a git repository");
  EXPECT_THAT(Check(runner, OptionsOf(runner)),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 128")));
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
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails at the first")));
}

TEST(CheckTest, AStatementTheSliceLeftAloneIsNotCredited) {
  // The slice adds unrelated_test (line 30) and edits a .bzl that old_test
  // (line 10) is made by; a .bzl edit does not change old_test's statement.
  ScriptedRunner runner = BzlRunner();
  runner.graph = TestsNamed("//dcfs:old_test\n//dcfs:unrelated_test\n");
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
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails at the first")));
}

TEST(CheckTest, ATouchedTestThatPassesWhileAnotherTouchedTestFailsIsRefused) {
  ScriptedRunner runner = BzlRunner();
  runner.graph = TestsNamed("//dcfs:foo_analysis_test\n//dcfs:foo_b_test\n");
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
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("//dcfs:foo_b_test passed at the first")));
}

TEST(CheckTest, AnOwnTargetThatTimedOutIsRefusedWhileAnotherOneFailed) {
  ScriptedRunner runner = BzlRunner();
  runner.graph = TestsNamed("//dcfs:foo_analysis_test\n//dcfs:foo_b_test\n");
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
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("//dcfs:foo_b_test did not fail at the "
                                    "first commit")));
}

TEST(CheckTest, OwnTargetsThatFailedToBuildOrWereNotRunAreRefusedByName) {
  ScriptedRunner runner = BzlRunner();
  runner.graph = TestsNamed(
      "//dcfs:foo_analysis_test\n//dcfs:foo_b_test\n//dcfs:foo_c_test\n");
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
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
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
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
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
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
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
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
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
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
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
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("name no test file or target")));
  ScriptedRunner suffix = BzlRunner();
  suffix.test_results[kFirstSha] =
      Exit(1,
           "ERROR: x/dcfs/foo_test.bzl:3:1: boom\n"
           "//dcfs:foo_analysis_test       FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report found, Check(suffix, OptionsOf(suffix)));
  EXPECT_TRUE(found.Accepted()) << FormatReport(found);
}

TEST(CheckTest, LoadsAreFollowedThroughStarlarkFilesAndRelativeLabels) {
  ScriptedRunner runner = BzlRunner();
  runner.graph = TestsNamed(
      "//dcfs:foo_analysis_test\n//dcfs:old_test\n//test/qemu:q_test\n");
  runner.answers[kGrepLoads] =
      Exit(0,
           // dcfs/BUILD.bazel loads helper.bzl by a relative label on the same
           // line, which loads the changed file: dcfs is a loader.
           "dcfs/BUILD.bazel:3:load(\":helper.bzl\", \"h\")\n"
           "dcfs/BUILD.bazel:4:load(\"@other//pkg:x.bzl\", \"x\")\n"
           "dcfs/BUILD.bazel:5:load(  # no label\n"
           "dcfs/helper.bzl:1:load(\"//dcfs:foo_test.bzl\", \"f\")\n"
           "--\n"
           // The label on the line after the parenthesis, naming a file of the
           // root package: no loader of the changed file.
           "test/qemu/BUILD.bazel:2:load(\n"
           "test/qemu/BUILD.bazel-3-    \"//:root.bzl\",\n"
           "BUILD.bazel:1:load(\"//dcfs:other.bzl\", \"o\")\n"
           "not a grep line\n"
           "tools:x:load(\"//dcfs:foo_test.bzl\")\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.targets,
              ElementsAre("//dcfs:foo_analysis_test", "//dcfs:old_test"));
}

TEST(CheckTest, RootRelativeLoadsAndUnusableLoadLabelsAreDistinguished) {
  ScriptedRunner runner = BzlRunner();
  runner.graph.push_back(TestRule("//:root_test"));
  runner.answers[kGrepLoads] =
      Exit(0,
           "BUILD.bazel:1:load(\":helper.bzl\", \"h\")\n"
           "BUILD.bazel-2-# note:7: not a load call\n"
           "helper.bzl:1:load(\"//dcfs:foo_test.bzl\", \"f\")\n"
           "dcfs/BUILD.bazel:1:load(\"//missing.bzl\", \"m\")\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.targets, ElementsAre("//:root_test"));
}

TEST(CheckErrorsTest, ARunnerThatCannotStartGitGrepIsNoVerdict) {
  ScriptedRunner runner = BzlRunner();
  runner.answers.erase(kGrepLoads);
  EXPECT_THAT(
      Check(runner, OptionsOf(runner)),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("unscripted command")));
  EXPECT_EQ(LastCheckout(runner), "git checkout -q step-x");
}

TEST(CheckTest, AMixedSliceCreditsANewDataReaderOutsideTheLoadingPackages) {
  ScriptedRunner runner = BzlRunner();
  runner.answers[DiffTree()] =
      Exit(0,
           "A\tdcfs/foo_test.bzl\nA\tdcfs/testdata/new_case.cfg\n"
           "M\tdcfs/BUILD.bazel\nM\ttools/BUILD.bazel\n");
  runner.answers[absl::StrCat("git cat-file -e ", kFirstSha,
                              ":tools/BUILD.bazel")] = Exit(0);
  runner.answers[absl::StrCat("git cat-file -e ", kParentSha,
                              ":tools/BUILD.bazel")] = Exit(0);
  ScriptBuildFile(runner, kParentSha, "tools", {});
  ScriptBuildFile(runner, kFirstSha, "tools",
                  {{.kind = "sh_test",
                    .name = "data_test",
                    .others = {{"data", "[\"//dcfs:testdata/new_case.cfg\"]",
                                "[//dcfs:testdata/new_case.cfg]"}}}});
  runner.answers[absl::StrCat(
      "git diff-tree -p -U0 --no-commit-id --no-renames --root ", kFirstSha,
      " -- tools/BUILD.bazel")] = Exit(0, Hunk(kDefaultStartLine, kSliceLines));
  runner.test_results[kFirstSha] =
      Exit(1,
           "ERROR: dcfs/testdata/new_case.cfg: missing input\n"
           "//dcfs:foo_analysis_test FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets,
              ElementsAre("//dcfs:foo_analysis_test", "//dcfs:old_test",
                          "//tools:data_test"));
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
  r.graph = TestsNamed("//dcfs:old_gen\n");
  ScriptDcfsRules(r, {OldGen("# old\n")}, {OldGen("# new\n")});
  r.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:old_gen                 FAILED in 1s\n");
  r.test_results[kLastSha] =
      Exit(0, "//dcfs:old_gen                 PASSED in 1s\n");
  return r;
}

void ExpectNothingIsAdded(ScriptedRunner &runner) {
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  // Nothing it touches is a test of the slice's, and no test lists a file it
  // changes: refused before any Bazel run, not judged at the first commit.
  EXPECT_THAT(report.reasons, Contains(HasSubstr("Fixes-test:")));
  EXPECT_THAT(BazelTests(runner), IsEmpty());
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
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
}

TEST(CheckTest, AChangedLineInsideTheStatementCreditsIt) {
  // The guard of the cases above: a code line of the statement itself.
  ScriptedRunner runner = GenRunner();
  ScriptDcfsHunks(runner, {Hunk(kSecondInsideLine, {"    arg3 = 2,"})});
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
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
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
}

TEST(CheckTest, ACodeLineReplacedByACommentInsideTheStatementCreditsIt) {
  ScriptedRunner runner = GenRunner();
  ScriptDcfsHunks(runner, {ReplacedHunk(kInsideLine, {"    arg3 = 1,"},
                                        {"    # arg3 gone"})});
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
}

TEST(CheckTest, ACachedFailureAndARepeatedFailureCreditATest) {
  for (const char *line :
       {"//dcfs:foo_analysis_test       (cached) FAILED in 0.2s\n",
        "//dcfs:foo_analysis_test       FAILED in 2 out of 3 in 1.0s\n"}) {
    ScriptedRunner runner = BzlRunner();
    runner.test_results[kFirstSha] = Exit(kBazelTestsFailed, line);
    ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
    EXPECT_TRUE(report.Accepted()) << line << FormatReport(report);
  }
}

TEST(CheckTest, AFlakyTestDoesNotCreditATest) {
  // Bazel's summary for a test that failed and then passed.
  ScriptedRunner runner = BzlRunner();
  runner.test_results[kFirstSha] = Exit(
      0, "//dcfs:foo_analysis_test  FLAKY, failed in 1 out of 3 in 1.0s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails")));
}

TEST(FormatReportTest, QuotesTheFailingNamesForTheMergeRecord) {
  ScriptedRunner runner = HappyRunner();
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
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
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  const std::string text = FormatReport(report);
  EXPECT_THAT(text, HasSubstr("test-first: REJECTED"));
  EXPECT_THAT(text, HasSubstr("passed at the first commit"));
}

}  // namespace
}  // namespace dcfs::test_first
