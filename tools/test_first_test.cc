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
  // The answer to a command no test scripted: a Starlark test file loads
  // skylib's unittest (the tool reads it to tell a test from a macro named like
  // one), and anything else is an error.
  static absl::StatusOr<CommandResult> Unscripted(const std::string &line) {
    if (line.starts_with("git show ") && line.ends_with("_test.bzl")) {
      return Exit(0,
                  "load(\"@bazel_skylib//lib:unittest.bzl\", \"asserts\")\n");
    }
    return InternalErrorBuilder() << "unscripted command: " << line;
  }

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
    if (found == answers.end()) return Unscripted(line);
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
};

// The options of a check of FIRST..LAST over the runner's test graph.
Options OptionsOf(const ScriptedRunner &runner) {
  // The scripted runner answers `bazel test` lines: it stands in for the gate.
  Options options = {.first = "FIRST",
                     .last = "LAST",
                     .bazel = {"bazel"},
                     .test_graph = GraphXml(runner.graph),
                     .test_list = TestList(runner.graph)};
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
  r.answers[std::string("git -c core.quotePath=false diff-tree --no-commit-id "
                        "--name-status -r "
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
  EXPECT_TRUE(IsTestFile("dcfs/testonly/files_test.cc"));
  EXPECT_TRUE(IsTestFile("formal/known_bugs/atime.cfg"));
  EXPECT_TRUE(IsTestFile("formal/limitations/x.cfg"));
  EXPECT_TRUE(IsTestFile("dcfs/BUILD.bazel"));
}

// Starlark tests: the repository's `*_test.bzl`
// (tools/warnings/flags_test.bzl, test/qemu/refusals_test.bzl), not any .bzl.
TEST(IsTestFileTest, RecognisesStarlarkTestsAndNothingElseStarlark) {
  EXPECT_TRUE(IsTestFile("tools/warnings/flags_test.bzl"));
  EXPECT_TRUE(IsTestFile("flags_test.bzl"));
  EXPECT_FALSE(IsTestFile("dcfs/testonly/helpers.bzl"));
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

// The code that gives verdicts about the product is code even where it lives
// under test/ or testonly/ (russ, 2026-12-13: "I thought we were a TDD
// project. What have you been doing if not tests first?"): BEFORE leaves it on
// BASE, and a commit that changes it needs a test that fails first.
TEST(IsTestFileTest, HelpersAndHarnessUnderTestAndTestonlyAreCode) {
  for (std::string_view path : {"dcfs/testonly/invariant_checker.cc",
                                "dcfs/testonly/invariant_checker.h",
                                "dcfs/testonly/files.cc",
                                "test/qemu/scripts/run-qemu.sh",
                                "test/qemu/scripts/mkfstools.py",
                                "test/qemu/uml_verdict.cc",
                                "test/qemu/uml_verdict.h",
                                "test/qemu/fake_qemu.cc",
                                "test/qemu/xfstests.bzl",
                                "test/qemu/guest/lib.sh",
                                "test/qemu/guest/init",
                                "test/qemu/guest/xfstests_lib.sh",
                                "test/qemu/guest/fault_lib.sh",
                                "test/qemu/guest/xfstests.shard.awk",
                                "test/qemu/guest/guest.cc",
                                "test/qemu/guest/golden.h",
                                "test/qemu/uml_provides.txt",
                                "test/qemu/need_kernel_config.txt",
                                "test/qemu/README.md",
                                "tools/testonly/pinned_guides_fixture.py"}) {
    EXPECT_FALSE(IsTestFile(path)) << path;
  }
}

TEST(IsTestFileTest, TestSourcesAndTheirDataAreTests) {
  for (std::string_view path :
       {"dcfs/testonly/files_test.cc",
        "test/qemu/guest/atime.sh",
        "test/qemu/guest/caller_capabilities_test.cc",
        "test/qemu/run_qemu_verdict_test.sh",
        "test/qemu/refusals_test.bzl",
        "test/qemu/testdata/cov_fixture.cc",
        "test/qemu/guest/xfstests.ext4.notrun",
        "test/qemu/guest/xfstests.slow.xfs.expected_failures",
        "test/qemu/guest/pjdfstest.btrfs.backing_failures",
        "test/qemu/guest/sibylfs.ext4.backing_divergences",
        "test/qemu/guest/sibylfs.xfs.expected_divergences",
        "test/qemu/guest/xfstests.ext4.excluded",
        "test/qemu/guest/xfstests.btrfs.slow",
        "test/qemu/guest/xfstests.skipped_reasons",
        "test/qemu/guest/pjdfstest.checks",
        "test/qemu/guest/io_budgets.txt",
        "test/qemu/guest/cpu_budgets.txt",
        "test/qemu/guest/request_budgets.txt",
        "test/qemu/guest/syscall_budgets.txt",
        "test/qemu/test_needs.txt",
        "test/qemu/guest/sync_point.golden",
        "formal/MC_dcfs.cfg",
        "formal/known_bugs/atime.cfg"}) {
    EXPECT_TRUE(IsTestFile(path)) << path;
  }
  // The data's names mean it only under test/.
  EXPECT_FALSE(IsTestFile("dcfs/io_budgets.txt"));
  EXPECT_FALSE(IsTestFile("third_party/pynfs/locking_tests.txt"));
  EXPECT_FALSE(IsTestFile("formal/trace_tests/gate_actions.txt"));
  EXPECT_FALSE(IsTestFile("tools/foo.notrun"));
}

// The weakens check reads the whole area, code of it included.
TEST(IsTestFileTest, TheTestAreaIsTheTestFilesAndWhatSitsBesideThem) {
  EXPECT_TRUE(IsTestArea("test/qemu/scripts/run-qemu.sh"));
  EXPECT_TRUE(IsTestArea("dcfs/testonly/invariant_checker.cc"));
  EXPECT_TRUE(IsTestArea("dcfs/foo_test.cc"));
  EXPECT_FALSE(IsTestArea("dcfs/foo.cc"));
  EXPECT_FALSE(IsTestArea("tools/test_first.cc"));
}

// The trace tests' macros and launcher glue are harness, as the QEMU macros
// are.
TEST(IsTestFileTest, TheFormalMacrosAndLauncherAreHarnessNotProduct) {
  for (std::string_view path : {"formal/trace.bzl", "formal/tlc_classes.bzl",
                                "formal/trace_validate.sh"}) {
    EXPECT_FALSE(IsTestFile(path)) << path;
    EXPECT_TRUE(IsTestArea(path)) << path;
  }
  // Not the specs themselves, and not a .bzl of a subdirectory.
  EXPECT_FALSE(IsTestArea("formal/dcfs.tla"));
  EXPECT_FALSE(IsTestArea("formal/spec_check/x.bzl"));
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

TEST(CheckTest, AcceptsTestsThatFailAtTheFirstCommit) {
  ScriptedRunner runner = HappyRunner();
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:foo_test"));
  EXPECT_EQ(report.at_first.outcome, Outcome::kTestsFailed);
  EXPECT_THAT(report.at_first.failing,
              ElementsAre("//dcfs:foo_test", "FooTest.Works"));
  // Left as found: the starting branch is checked out again, and the last
  // commit is never checked out.
  EXPECT_THAT(runner.Checkouts(),
              ElementsAre(std::string("git checkout -q --detach ") + kFirstSha,
                          std::string("git checkout -q --detach ") + kParentSha,
                          std::string("git checkout -q --detach ") + kFirstSha,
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

// The `git grep` that reads every Starlark load.
constexpr char kGrepLoads[] = "git grep -n -A1 -e load( -- *.bzl *BUILD.bazel";

// The `bazel test` line of the check for `targets`, with no caller's flags.
std::string TestLine(std::string_view targets) {
  return absl::StrCat(
      "bazel test --keep_going --test_output=errors --color=no --curses=no ",
      targets);
}

TEST(CheckTest, TheFirstStageRunsOnlyTheTestsTheSliceAddsOrChanges) {
  // bar_test reads the slice's data file but is not the slice's own: it does
  // not run at the first commit (the history gate's AFTER run has it).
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
  EXPECT_THAT(BazelTests(runner), ElementsAre(TestLine("//dcfs:foo_test")));
}

// A slice whose first commit changes only a data file that foo_test reads, so
// it has no test of its own. The commits after it change dcfs/foo.cc, which
// baz_test reads.
ScriptedRunner DataOnlyRunner() {
  ScriptedRunner r = HappyRunner();
  r.answers[absl::StrCat(
      "git -c core.quotePath=false diff-tree --no-commit-id --name-status -r "
      "--no-renames --root ",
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
  // The red pass runs foo_test alone.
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
  EXPECT_THAT(BazelTests(runner), ElementsAre(TestLine("//dcfs:foo_test")));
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
  EXPECT_THAT(
      BazelTests(runner),
      ElementsAre(TestLine("//dcfs:foo_test //dcfs:other_reader_test")));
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
  EXPECT_THAT(FormatReport(report), Not(HasSubstr("at last")));
}

// A slice whose first commit changes no test file, with the tests a
// `Fixes-test:` trailer names (Options::fixes_test): baz_test reads
// dcfs/foo.cc, which the code changes; qux_test reads nothing it changes.
ScriptedRunner FixesRunner() {
  ScriptedRunner r;
  r.answers["git status --porcelain"] = Exit(0, "");
  r.answers["git rev-parse --abbrev-ref HEAD"] = Exit(0, "step-x\n");
  r.answers["git rev-parse --verify FIRST^{commit}"] = Exit(0, kFirstSha);
  r.answers["git rev-parse --verify LAST^{commit}"] = Exit(0, kLastSha);
  r.answers[std::string("git merge-base --is-ancestor ") + kFirstSha + " " +
            kLastSha] = Exit(0, "");
  r.answers[std::string("git -c core.quotePath=false diff-tree --no-commit-id "
                        "--name-status -r "
                        "--no-renames --root ") +
            kFirstSha] = Exit(0, "");
  r.graph = {
      TestRule("//dcfs:baz_test", {"//dcfs:baz_test.cc"}, {"//dcfs:foo.cc"}),
      TestRule("//dcfs:qux_test", {"//dcfs:qux_test.cc"})};
  return r;
}

Options FixesOptions(const ScriptedRunner &runner,
                     std::vector<std::string> names) {
  Options options = OptionsOf(runner);
  options.fixes_test = std::move(names);
  return options;
}

TEST(CheckTest, FixesTestsOfASliceWithNoTestFileRunAloneAtTheFirstCommit) {
  ScriptedRunner runner = FixesRunner();
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:baz_test                FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(
      Report report, Check(runner, FixesOptions(runner, {"//dcfs:baz_test"})));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.at_first.failed, ElementsAre("//dcfs:baz_test"));
  EXPECT_THAT(BazelTests(runner), ElementsAre(TestLine("//dcfs:baz_test")));
  EXPECT_THAT(report.ran, ElementsAre("//dcfs:baz_test"));
  EXPECT_THAT(runner.Checkouts(),
              ElementsAre(std::string("git checkout -q --detach ") + kFirstSha,
                          "git checkout -q step-x"));
}

TEST(CheckTest, AFixesTestThatPassesAtTheFirstCommitIsRefused) {
  ScriptedRunner runner = FixesRunner();
  runner.test_results[kFirstSha] =
      Exit(0, "//dcfs:baz_test                PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(
      Report report, Check(runner, FixesOptions(runner, {"//dcfs:baz_test"})));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, Contains(AllOf(HasSubstr("//dcfs:baz_test"),
                                             HasSubstr("must fail"))));
}

TEST(CheckTest, AFixesTestThatDidNotRunAtTheFirstCommitIsRefused) {
  // Another test failed; baz_test has no verdict.
  ScriptedRunner runner = FixesRunner();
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
}

TEST(CheckTest, AFixesTestThatNamesNoTestIsRefusedBeforeAnyBazelRun) {
  ScriptedRunner runner = FixesRunner();
  ASSERT_OK_AND_ASSIGN(
      Report report, Check(runner, FixesOptions(runner, {"//dcfs:nope_test"})));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, ElementsAre(AllOf(HasSubstr("//dcfs:nope_test"),
                                                HasSubstr("names no test"))));
  EXPECT_THAT(BazelTests(runner), IsEmpty());
  EXPECT_THAT(runner.Checkouts(), ElementsAre("git checkout -q step-x"));
}

TEST(CheckTest, FixesTestsRunWithTheTestsTheSliceAddsAndEachMustFail) {
  // foo_test is the slice's own; baz_test is named. One run has both.
  ScriptedRunner runner = HappyRunner();
  runner.graph.push_back(
      TestRule("//dcfs:baz_test", {"//dcfs:baz_test.cc"}, {"//dcfs:foo.cc"}));
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:baz_test                FAILED in 1s\n"
           "//dcfs:foo_test                FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(
      Report report, Check(runner, FixesOptions(runner, {"//dcfs:baz_test"})));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(BazelTests(runner),
              ElementsAre(TestLine("//dcfs:baz_test //dcfs:foo_test")));
  // A named test that passes there refuses the slice.
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:baz_test                PASSED in 1s\n"
           "//dcfs:foo_test                FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(
      Report refused, Check(runner, FixesOptions(runner, {"//dcfs:baz_test"})));
  EXPECT_FALSE(refused.Accepted());
  EXPECT_THAT(refused.reasons, Contains(AllOf(HasSubstr("//dcfs:baz_test"),
                                              HasSubstr("must fail"))));
}

TEST(CheckTest, AFixesTestThatIsTheSlicesOwnTestIsRefused) {
  // The slice changes foo_test's own source: it may edit the test to make it
  // pass, and its own cases need to fail first, not be named.
  ScriptedRunner runner = HappyRunner();
  ASSERT_OK_AND_ASSIGN(
      Report report, Check(runner, FixesOptions(runner, {"//dcfs:foo_test"})));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(AllOf(HasSubstr("//dcfs:foo_test"),
                                HasSubstr("it is the slice's own test; it "
                                          "needs no Fixes-test"))));
  EXPECT_THAT(BazelTests(runner), IsEmpty());
}

TEST(CheckTest, ABuildFailureAtTheFirstCommitCountsAsFailingAndIsLabelled) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] =
      Exit(1,
           "ERROR: dcfs/foo_test.cc: no member 'Bar'\n"
           "//dcfs:foo_test                FAILED TO BUILD\n");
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

// The width of the line that closes a failing test's log in Bazel's output.
constexpr size_t kBazelRule = 80;

// The log `bazel test --test_output=errors` prints for a failing `target`: its
// opening line, `body`, the line of equal signs, and Bazel's next line.
std::string LogOf(std::string_view target, std::string_view body) {
  return absl::StrCat("==================== Test output for ", target, ":\n",
                      body, "\n", std::string(kBazelRule, '='),
                      "\nINFO: Build completed, 1 test FAILED\n");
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
  r.answers[absl::StrCat(
      "git -c core.quotePath=false diff-tree --no-commit-id --name-status -r "
      "--no-renames --root ",
      kFirstSha)] =
      Exit(0, absl::StrCat("A\t", file, "\nM\tdcfs/BUILD.bazel\n"));
  r.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           absl::StrCat(
               failed_case.empty() ? "" : LogOf("//dcfs:foo_test", failed_case),
               "//dcfs:foo_test                FAILED in 1s\n"
               "//dcfs:foo_b_test              PASSED in 1s\n"));
  r
      .answers[absl::StrCat("git -c core.quotePath=false diff-tree -p -U0 "
                            "--no-commit-id --no-renames "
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
  std::string diff = absl::StrCat(
      "git -c core.quotePath=false diff-tree -p -U0 --no-commit-id "
      "--no-renames --root ",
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
           "//dcfs:foo_test                FAILED TO BUILD\n"
           "//dcfs:foo_b_test              PASSED in 1s\n");
  // The run ended in a build failure, but foo_b_test's own test.xml says it ran
  // FooTest.Old, none of the changed cases: the cases are known and it passes
  // honestly beside foo_test, which failed to build.
  EXPECT_THAT(reasons(runner), IsEmpty());
  runner.written_by_test.clear();
  EXPECT_THAT(reasons(runner), Contains(Unknown("no test.xml for")));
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
  std::string diff = absl::StrCat(
      "git -c core.quotePath=false diff-tree -p -U0 --no-commit-id "
      "--no-renames --root ",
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
      Exit(1,
           "ERROR: dcfs/foo_test.cc: no member 'Bar'\n"
           "//dcfs:foo_test                FAILED TO BUILD\n"
           "//dcfs:foo_b_test              FAILED TO BUILD\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_EQ(report.at_first.outcome, Outcome::kBuildFailed);
}

TEST(CheckTest, RejectsAFirstCommitThatTouchesCode) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[std::string("git -c core.quotePath=false diff-tree "
                             "--no-commit-id --name-status -r "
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
// `extra` (lines of `git -c core.quotePath=false diff-tree --name-status`), and
// whose capture docs/plan/notes/F12/captures/red.log records `exit_status`.
ScriptedRunner EvidenceRunner(std::string_view extra, int exit_status,
                              std::string_view subject = "F12: dcfs: tests") {
  ScriptedRunner runner = HappyRunner();
  runner.answers[std::string("git -c core.quotePath=false diff-tree "
                             "--no-commit-id --name-status -r "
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

// The grep of the tree `rev` for the guest scripts that tests name, as the tool
// asks for it, and its answer: the lines of the BUILD files and macros that
// name one.
std::string NamedGrepLine(std::string_view rev) {
  return absl::StrCat(
      "git grep -h -o -E (guest_script|e2e_script)[[:space:]]*=[[:space:]]*\""
      "[A-Za-z0-9_./"
      "-]+\\.sh\"|^[[:space:]]*\"[a-z0-9_]+\":[[:space:]]*dict\\( ",
      rev, " -- :(glob)test/**/BUILD.bazel :(glob)test/**/*.bzl");
}

constexpr char kNamedByTests[] =
    "guest_script = \"guest/idle_long.sh\"\n"
    "guest_script = \"guest/idle_short.sh\"\n"
    "guest_script = \"guest/bench_full.sh\"\n"
    "guest_script = \"guest/atime.sh\"\n"
    "guest_script = \"guest/xbench.sh\"\n"
    "e2e_script = \"cancel.sh\"\n"
    "    \"crash\": dict(\n";

// A runner whose first commit changes `changed` (lines of `git -c
// core.quotePath=false diff-tree
// --name-status`), and whose tests name atime.sh, xbench.sh, cancel.sh and
// crash.sh at the tip `kTipSha` and nothing at the base.
constexpr char kTipSha[] = "3333333333333333333333333333333333333333";

// The grep of the guest scripts of `rev`, for the bodies of tests, and the
// lines it answers with: idle.sh is sourced by two tests' scripts only;
// bench.sh by a test's script and a library; systemd_install.sh by the image's
// init.
std::string BodiesGrepLine(std::string_view rev) {
  return absl::StrCat("git grep -I --no-color -e  ", rev,
                      " -- :(glob)test/qemu/guest/*.sh test/qemu/guest/init");
}

std::string GuestSourcing(std::string_view rev) {
  std::string at = absl::StrCat(rev, ":test/qemu/guest/");
  return absl::StrCat(at, "idle_long.sh:. \"${DIR}/idle.sh\"\n", at,
                      "idle_short.sh:. \"${DIR}/idle.sh\"\n", at,
                      "idle.sh:. \"${DIR}/lib.sh\"\n", at,
                      "bench_full.sh:. \"${DIR}/bench.sh\"\n", at,
                      "fault_lib.sh:. \"${DIR}/bench.sh\"\n", at,
                      "lib.sh:# idle.sh is named in no line of code here\n", at,
                      "init:/tests/systemd_install.sh\n", at,
                      "systemd_install.sh:true\n", at, "helper.sh:true\n");
}

ScriptedRunner CodeRunner(std::string_view changed) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[std::string("git -c core.quotePath=false diff-tree "
                             "--no-commit-id --name-status -r "
                             "--no-renames --root ") +
                 kFirstSha] = Exit(0, std::string(changed));
  runner.answers[NamedGrepLine(kTipSha)] = Exit(0, kNamedByTests);
  runner.answers[NamedGrepLine(absl::StrCat(kFirstSha, "^"))] = Exit(1, "");
  runner.answers[BodiesGrepLine(kTipSha)] = Exit(0, GuestSourcing(kTipSha));
  runner.answers[BodiesGrepLine(absl::StrCat(kFirstSha, "^"))] = Exit(1, "");
  return runner;
}

std::vector<std::string> Lines(const std::vector<FileSide> &sides) {
  std::vector<std::string> lines;
  lines.reserve(sides.size());
  for (const FileSide &side : sides) {
    lines.emplace_back(absl::StrCat(side.side, ": ", side.path));
  }
  return lines;
}

// A `*_test.bzl` is a Starlark test only when it loads a test framework: the
// QEMU suite's macros are named like tests and are code.
TEST(NonTestFilesTest, AStarlarkMacroNamedLikeATestIsCode) {
  ScriptedRunner runner = CodeRunner(
      "M\ttest/qemu/qemu_test.bzl\n"
      "M\ttest/qemu/refusals_test.bzl\n"
      "M\ttools/warnings/no_exceptions_test.bzl\n");
  runner.answers[absl::StrCat("git show ", kFirstSha,
                              ":test/qemu/qemu_test.bzl")] =
      Exit(0, "def qemu_test(name):\n    native.sh_test(name = name)\n");
  runner.answers[absl::StrCat("git show ", kFirstSha,
                              ":tools/warnings/no_exceptions_test.bzl")] =
      Exit(0, "load(\"@bazel_skylib//rules:diff_test.bzl\", \"diff_test\")\n");
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> files,
                       NonTestFiles(runner, kFirstSha));
  EXPECT_THAT(files, ElementsAre("test/qemu/qemu_test.bzl"));
}

// A `*_test.bzl` is a test by a real `load(` of the testing framework: a label
// a comment or a docstring names is nothing.
TEST(NonTestFilesTest, AStarlarkTestFileIsOneThatLoadsTheTestFramework) {
  ScriptedRunner runner = CodeRunner(
      "M\ttools/warnings/commented_test.bzl\n"
      "M\ttools/warnings/documented_test.bzl\n"
      "M\ttools/warnings/wrapped_test.bzl\n");
  runner.answers[absl::StrCat("git show ", kFirstSha,
                              ":tools/warnings/commented_test.bzl")] =
      Exit(0,
           "# load(\"@bazel_skylib//lib:unittest.bzl\", \"unittest\")\n"
           "def macro(name):\n    pass\n");
  runner.answers[absl::StrCat("git show ", kFirstSha,
                              ":tools/warnings/documented_test.bzl")] =
      Exit(0,
           "\"\"\"Uses @bazel_skylib//lib:unittest.bzl, loads it not.\"\"\"\n"
           "def macro(name):\n    pass\n");
  runner.answers[absl::StrCat("git show ", kFirstSha,
                              ":tools/warnings/wrapped_test.bzl")] =
      Exit(0,
           "load(\n    \"@bazel_skylib//lib:unittest.bzl\",\n"
           "    \"unittest\",\n)\n");
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> files,
                       NonTestFiles(runner, kFirstSha));
  EXPECT_THAT(files, ElementsAre("tools/warnings/commented_test.bzl",
                                 "tools/warnings/documented_test.bzl"));
}

// Helpers and harness under test/ and testonly/ are code: BEFORE leaves them
// on BASE (russ, 2026-12-13).
TEST(NonTestFilesTest, HelpersAndHarnessUnderTestAndTestonlyAreCode) {
  ScriptedRunner runner = CodeRunner(
      "M\tdcfs/testonly/invariant_checker.cc\n"
      "M\tdcfs/dir_cache_fs_test.cc\n"
      "M\ttest/qemu/scripts/run-qemu.sh\n"
      "M\ttest/qemu/uml_verdict.cc\n"
      "M\ttest/qemu/qemu_test.bzl\n"
      "M\ttest/qemu/guest/lib.sh\n"
      "M\ttest/qemu/guest/init\n"
      "M\ttest/qemu/guest/xfstests_lib.sh\n"
      "M\ttest/qemu/guest/xfstests.shard.awk\n"
      "M\ttest/qemu/guest/bench.sh\n"
      "M\tdcfs/BUILD.bazel\n");
  runner.answers[absl::StrCat("git show ", kFirstSha,
                              ":test/qemu/qemu_test.bzl")] =
      Exit(0, "def qemu_test(name):\n    native.sh_test(name = name)\n");
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> files,
                       NonTestFiles(runner, kFirstSha, kTipSha));
  EXPECT_THAT(
      files,
      ElementsAre("dcfs/testonly/invariant_checker.cc",
                  "test/qemu/scripts/run-qemu.sh", "test/qemu/uml_verdict.cc",
                  "test/qemu/qemu_test.bzl", "test/qemu/guest/lib.sh",
                  "test/qemu/guest/init", "test/qemu/guest/xfstests_lib.sh",
                  "test/qemu/guest/xfstests.shard.awk",
                  "test/qemu/guest/bench.sh"));
}

// A guest script is a test's own only if a test names it: by `guest_script`,
// by `e2e_script`, or as a key of a dict of scripts the BUILD file runs.
// Whole names only: xbench.sh is named, so bench.sh is not.
TEST(NonTestFilesTest, AGuestScriptIsATestsOwnOnlyIfATestNamesIt) {
  ScriptedRunner runner = CodeRunner(
      "M\ttest/qemu/guest/atime.sh\n"
      "M\ttest/qemu/guest/cancel.sh\n"
      "M\ttest/qemu/guest/crash.sh\n"
      "M\ttest/qemu/guest/xbench.sh\n"
      "M\ttest/qemu/guest/bench.sh\n"
      "M\ttest/qemu/guest/bench.sh.orig\n"
      "M\ttest/qemu/guest/xfstests.ext4.notrun\n"
      "M\ttest/qemu/guest/io_budgets.txt\n"
      "M\ttest/qemu/testdata/cov_fixture.cc\n"
      "M\ttest/qemu/guest/caller_capabilities_test.cc\n"
      "M\tthird_party/pynfs/baseline.txt\n"
      "M\tformal/trace_tests/attr_change.log\n"
      "M\tformal/trace_tests/gate_hold_across_wait.cfg\n");
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> files,
                       NonTestFiles(runner, kFirstSha, kTipSha));
  EXPECT_THAT(files, ElementsAre("test/qemu/guest/bench.sh",
                                 "test/qemu/guest/bench.sh.orig"));
}

// A guest script that no test names but that only tests' scripts source is the
// body of those tests, and a test source: idle.sh. One that a library or the
// image also sources is a helper (bench.sh, systemd_install.sh), and one that
// nothing sources is code.
TEST(NonTestFilesTest, AGuestScriptOnlyTestsSourceIsThatTestsBody) {
  ScriptedRunner runner = CodeRunner(
      "M\ttest/qemu/guest/idle.sh\n"
      "M\ttest/qemu/guest/bench.sh\n"
      "M\ttest/qemu/guest/systemd_install.sh\n"
      "M\ttest/qemu/guest/helper.sh\n");
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> files,
                       NonTestFiles(runner, kFirstSha, kTipSha));
  EXPECT_THAT(files, ElementsAre("test/qemu/guest/bench.sh",
                                 "test/qemu/guest/systemd_install.sh",
                                 "test/qemu/guest/helper.sh"));
}

// The side is decided once, on the tip's tree: a commit that adds a helper
// nothing names yet, and one that names a script a later commit adds, split
// the range no differently from a single commit.
TEST(NonTestFilesTest, AGuestScriptsSideIsThatOfTheTipNotOfTheCommit) {
  ScriptedRunner runner = CodeRunner(
      "A\ttest/qemu/guest/helper.sh\n"
      "A\ttest/qemu/guest/atime.sh\n");
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> files,
                       NonTestFiles(runner, kFirstSha, kTipSha));
  EXPECT_THAT(files, ElementsAre("test/qemu/guest/helper.sh"));
  EXPECT_THAT(runner.calls, Contains(NamedGrepLine(kTipSha)));
  EXPECT_THAT(runner.calls, Not(Contains(NamedGrepLine(kFirstSha))));
}

// A commit that changes a test's script and deletes a helper reads the tip's
// tree for the one and the base's for the other, each once.
TEST(NonTestFilesTest,
     ADeletedGuestScriptIsJudgedByTheBaseTreeAndTheRestByTheTip) {
  ScriptedRunner runner = CodeRunner(
      "M\ttest/qemu/guest/atime.sh\n"
      "D\ttest/qemu/guest/bench.sh\n"
      "D\ttest/qemu/guest/old_test_script.sh\n"
      "M\ttest/qemu/guest/cancel.sh\n");
  constexpr char kBaseSha[] = "4444444444444444444444444444444444444444";
  runner.answers[NamedGrepLine(kBaseSha)] =
      Exit(0, "guest_script = \"guest/old_test_script.sh\"\n");
  runner.answers[BodiesGrepLine(kBaseSha)] = Exit(1, "");
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> files,
                       NonTestFiles(runner, kFirstSha, kTipSha, kBaseSha));
  EXPECT_THAT(files, ElementsAre("test/qemu/guest/bench.sh"));
  EXPECT_EQ(absl::c_count(runner.calls, NamedGrepLine(kTipSha)), 1);
  EXPECT_EQ(absl::c_count(runner.calls, NamedGrepLine(kBaseSha)), 1);
  EXPECT_EQ(absl::c_count(runner.calls, BodiesGrepLine(kBaseSha)), 1);
}

TEST(NonTestFilesTest, NoGuestScriptChangedReadsNoGuestScript) {
  ScriptedRunner runner = CodeRunner("M\tdcfs/testonly/process.cc\n");
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> files,
                       NonTestFiles(runner, kFirstSha));
  EXPECT_THAT(files, ElementsAre("dcfs/testonly/process.cc"));
  EXPECT_THAT(runner.calls, Not(Contains(StartsWith("git grep"))));
}

// A path with a space and a byte outside ASCII is read as it is, not as git
// quotes it: the command is told not to quote.
TEST(FileSidesTest, APathWithASpaceAndANonAsciiByteIsReadAsItIs) {
  ScriptedRunner runner = CodeRunner("M\tdcfs/caf\xc3\xa9 menu.cc\n");
  ASSERT_OK_AND_ASSIGN(std::vector<FileSide> sides,
                       FileSides(runner, kFirstSha, kTipSha));
  EXPECT_THAT(Lines(sides),
              ElementsAre("product code: dcfs/caf\xc3\xa9 menu.cc"));
  EXPECT_THAT(runner.calls, Contains(HasSubstr("core.quotePath=false")));
}

TEST(FileSidesTest, SaysWhichSideEachFileOfACommitIsCountedOn) {
  ScriptedRunner runner = CodeRunner(
      "M\ttest/qemu/scripts/run-qemu.sh\n"
      "M\ttest/qemu/guest/atime.sh\n"
      "M\ttest/qemu/guest/lib.sh\n"
      "M\tformal/trace.bzl\n"
      "M\ttest/qemu/guest/xfstests.ext4.notrun\n"
      "M\tdcfs/dir_cache_fs_test.cc\n"
      "M\tdcfs/BUILD.bazel\n"
      "M\tdcfs/foo.cc\n"
      "M\tREADME.md\n"
      "A\ttools/repo_shape_long_lines.txt\n");
  ASSERT_OK_AND_ASSIGN(std::vector<FileSide> sides,
                       FileSides(runner, kFirstSha, kTipSha));
  EXPECT_THAT(Lines(sides),
              ElementsAre("harness code: test/qemu/scripts/run-qemu.sh",
                          "test source: test/qemu/guest/atime.sh",
                          "harness code: test/qemu/guest/lib.sh",
                          "harness code: formal/trace.bzl",
                          "test data: test/qemu/guest/xfstests.ext4.notrun",
                          "test source: dcfs/dir_cache_fs_test.cc",
                          "build file: dcfs/BUILD.bazel",
                          "product code: dcfs/foo.cc", "docs: README.md",
                          "evidence: tools/repo_shape_long_lines.txt"));
}

// The workspace's own build files (the module, the flags, the Bazel version)
// are product code: they change what is built, so a commit that changes them
// needs a test that fails first, and the product question puts them back.
TEST(FileSidesTest, AWorkspaceFileIsProductCode) {
  ScriptedRunner runner = CodeRunner(
      "M\tMODULE.bazel\n"
      "M\tMODULE.bazel.lock\n"
      "M\t.bazelrc\n"
      "M\t.bazelversion\n"
      "M\tWORKSPACE.bazel\n");
  ASSERT_OK_AND_ASSIGN(std::vector<FileSide> sides,
                       FileSides(runner, kFirstSha, kTipSha));
  EXPECT_THAT(Lines(sides), ElementsAre("product code: MODULE.bazel",
                                        "product code: MODULE.bazel.lock",
                                        "product code: .bazelrc",
                                        "product code: .bazelversion",
                                        "product code: WORKSPACE.bazel"));
  EXPECT_FALSE(IsTestFile("MODULE.bazel"));
  EXPECT_FALSE(IsTestFile(".bazelrc"));
}

// A filegroup may gain a test file in its srcs, by the same reading of what a
// test file is: a guest helper no test names is code there too.
TEST(BuildRuleViolationsTest, AFilegroupEntryIsATestByTheCallersReading) {
  auto rule = [](std::vector<std::string> srcs) {
    BuildRule r;
    r.kind = "filegroup";
    r.name = "guest_scripts";
    r.srcs = std::move(srcs);
    r.text = absl::StrJoin(*r.srcs, ",");
    return r;
  };
  std::vector<BuildRule> before = {rule({"guest/atime.sh"})};
  std::vector<BuildRule> after = {rule({"guest/atime.sh", "guest/bench.sh"})};
  EXPECT_THAT(BuildRuleViolations(before, after, "test/qemu"), IsEmpty());
  EXPECT_THAT(BuildRuleViolations(before, after, "test/qemu",
                                  [](std::string_view path) {
                                    return path != "test/qemu/guest/bench.sh";
                                  }),
              Not(IsEmpty()));
}

// A range's test only: the tool reports each case that failed as red by case.
TEST(CheckTest, ACaseThatFailsOnBasesHelperIsRedByTheCase) {
  ScriptedRunner runner = HappyRunner();
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_case, ElementsAre("//dcfs:foo_test"));
  EXPECT_THAT(report.red_by_build, IsEmpty());
  EXPECT_THAT(FormatReport(report), HasSubstr("red by case: //dcfs:foo_test"));
}

// The same range where the new case passes on BASE: refused.
TEST(CheckTest, ACaseThatPassesOnBasesHelperIsRefused) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] =
      Exit(0, "//dcfs:foo_test                PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.red_by_case, IsEmpty());
  EXPECT_THAT(FormatReport(report), Not(HasSubstr("red by")));
}

// A test that needs the range's helper, which stays on BASE, fails to build
// there with an error that names the test's own file: red, but by the build,
// which the report says.
TEST(CheckTest, ATestThatNeedsTheRangesHelperIsRedByBuildAndSaysSo) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] =
      Exit(1,
           "ERROR: /ws/dcfs/foo_test.cc:3:10: fatal error: "
           "dcfs/testonly/new_helper.h: No such file\n"
           "//dcfs:foo_test                FAILED TO BUILD\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_build, ElementsAre("//dcfs:foo_test"));
  EXPECT_THAT(report.red_by_case, IsEmpty());
  EXPECT_THAT(FormatReport(report), HasSubstr("red by build: //dcfs:foo_test"));
}

// A Fixes-test target that fails is red too, and counted.
TEST(CheckTest, AFixesTestTargetThatFailsIsCountedAsRed) {
  ScriptedRunner runner = HappyRunner();
  runner.graph.push_back(
      TestRule("//dcfs:other_test", {"//dcfs:other_test.cc"}));
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_test                FAILED in 9s\n"
           "//dcfs:other_test              FAILED in 9s\n"
           "[  FAILED  ] FooTest.Works (0 ms)\n"
           "[  FAILED  ] 1 test, listed below:\n"
           "[  FAILED  ] FooTest.Works\n");
  Options options = OptionsOf(runner);
  options.fixes_test = {"//dcfs:other_test"};
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_case,
              UnorderedElementsAre("//dcfs:foo_test", "//dcfs:other_test"));
}

// An error that names no file of the target is no red, helper or not.
TEST(CheckTest, ABuildErrorThatNamesNoFileOfTheTargetIsNotRedByBuild) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] =
      Exit(1,
           "ERROR: /ws/dcfs/other.cc:3:10: no such file\n"
           "//dcfs:foo_test                FAILED TO BUILD\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.red_by_build, IsEmpty());
}

// A target with two changed cases, one that fails on BASE and one that calls
// nothing new and passes, is red by its own outcome. What the tool does with
// the passing case depends on what it can read: with a passed target beside it,
// whose test.xml it reads for the cases that ran, every changed case must have
// failed somewhere and the passing one is refused by name; with no target that
// passed it reads no case file, and the red target is all there is.
TEST(CheckTest,
     ARedTargetWithAPassingChangedCaseIsRefusedWhenAnotherTargetPassed) {
  std::string hunk =
      "@@ -3,0 +4,8 @@\n+\n+TEST(FooTest, New) {\n+  EXPECT_TRUE(false);\n+}\n"
      "+\n+TEST(FooTest, Also) {\n+  EXPECT_TRUE(true);\n+}\n";
  std::string source = absl::StrCat(
      kCaseSource, "\nTEST(FooTest, Also) {\n  EXPECT_TRUE(true);\n}\n");
  ScriptedRunner runner =
      CaseVariantRunner(hunk, Failed("FooTest.New"), "FooTest.Old", source);
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("FooTest.Also did not fail at the first "
                                    "commit in any target that ran it")));
  EXPECT_THAT(report.red_by_case, Contains("//dcfs:foo_test"));
}

// A target that fails only in a case the range does not change is no red of the
// range's: the report says so, and the changed case that passed is refused.
TEST(CheckTest, ATargetThatFailedOnlyInUnchangedCasesIsSaidSo) {
  ScriptedRunner runner =
      CaseVariantRunner(kNewCaseHunk, Failed("FooTest.Old"), "FooTest.Old");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.red_in_unchanged_cases, Contains("//dcfs:foo_test"));
  EXPECT_THAT(report.red_by_case, IsEmpty());
  EXPECT_FALSE(report.Accepted());
}

TEST(CheckTest, ARedTargetWithAPassingChangedCaseAloneIsRed) {
  ScriptedRunner runner = HappyRunner();
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_case, ElementsAre("//dcfs:foo_test"));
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
  runner.answers[std::string("git -c core.quotePath=false diff-tree "
                             "--no-commit-id --name-status -r "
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
  runner.answers[std::string("git -c core.quotePath=false diff-tree "
                             "--no-commit-id --name-status -r "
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
  runner.answers[std::string("git -c core.quotePath=false diff-tree "
                             "--no-commit-id --name-status -r "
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
      "git -c core.quotePath=false diff-tree --no-commit-id --name-status -r "
      "--no-renames --root ",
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
  EXPECT_THAT(report.at_first.passed, Not(Contains("//dcfs:asan_test")));
  // Only what ran is named for the history gate to run again.
  EXPECT_THAT(report.ran, ElementsAre("//dcfs:foo_test"));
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
                          "//c:v   (cached) PASSED in 0.1s\n"
                          "//d:w   (3/4 cached) PASSED in 0.1s\n"
                          "//e:x   (3/4 cached) FAILED in 1 out of 4 in 2s\n"),
              ElementsAre("//a:t", "//c:v", "//d:w"));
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
    named.test_results[kFirstSha] =
        Exit(1, absl::StrCat(error,
                             "//dcfs:foo_test                FAILED TO "
                             "BUILD\n"));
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

// What `git -c core.quotePath=false diff-tree -p -U0` prints for
// dcfs/BUILD.bazel in the first commit: the hunks, which say which lines of the
// file the commit touched.
void ScriptDcfsHunks(ScriptedRunner &runner,
                     std::initializer_list<std::string> hunks) {
  runner
      .answers[absl::StrCat("git -c core.quotePath=false diff-tree -p -U0 "
                            "--no-commit-id --no-renames --root ",
                            kFirstSha, " -- dcfs/BUILD.bazel")] =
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
  EXPECT_THAT(BazelTests(runner), ElementsAre(TestLine("//dcfs:new_test")));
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

// A new test target that exists only at the tip: its BUILD statement is laid
// over BASE, so it exists in BEFORE. It is red only by failing or by failing to
// build with an error naming its own files or lines, not for being new.
TEST(CheckTest, ANewTargetIsRedByBuildOnlyWhenTheErrorNamesItsLines) {
  ScriptedRunner runner = NewTargetRunner();
  ScriptBuildFile(runner, kFirstSha, "dcfs",
                  {OldTest(), NewTest("new_test", kNewTargetLine)});
  runner.test_results[kFirstSha] = Exit(
      1, absl::StrCat("ERROR: /ws/dcfs/BUILD.bazel:", kNewTargetLine + 1,
                      ":8: RunfilesTree dcfs/new_test.runfiles failed: "
                      "missing input file '//dcfs:elsewhere/new_case.cfg'\n"
                      "//dcfs:new_test                FAILED TO BUILD\n"));
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_build, ElementsAre("//dcfs:new_test"));
}

TEST(CheckTest, ANewTargetThatFailsIsRedByTheCase) {
  ScriptedRunner runner = NewTargetRunner();
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_case, ElementsAre("//dcfs:new_test"));
}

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

// The question mode (Options::required_files): the first commit is the tip's
// tree with one kind of the range's code put back as BASE has it, and the
// required files are the ones it asks about. What else differs from BASE (docs,
// other code, waived commits' files) is at the tip, and no concern of the
// check.
ScriptedRunner QuestionRunner() {
  ScriptedRunner r = HappyRunner();
  r.answers[DiffTree()] = Exit(0,
                               "M\tdocs/plan/followups/F1.tsv\n"
                               "A\tdcfs/foo_test.cc\n"
                               "M\tdcfs/core.cc\n"
                               "A\tdcfs/testdata/case.txt\n"
                               "M\tdcfs/BUILD.bazel\n");
  // The package of the target the question runs loads.
  r.answers[kQueryDcfs] = Exit(0, "");
  return r;
}

Options QuestionOptions(const ScriptedRunner &runner) {
  Options options = OptionsOf(runner);
  options.question_mode = true;
  options.required_files = {"dcfs/foo_test.cc", "dcfs/testdata/case.txt",
                            "dcfs/BUILD.bazel"};
  return options;
}

TEST(QuestionTest, OnlyTheRequiredFilesAreJudgedTheRestIsAtTheTip) {
  ScriptedRunner runner = QuestionRunner();
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, QuestionOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:foo_test"));
  EXPECT_THAT(report.red_by_case, ElementsAre("//dcfs:foo_test"));
  // The check of a slice of tests refuses the same commit: dcfs/core.cc is no
  // test file.
  ScriptedRunner slice = QuestionRunner();
  slice.answers[DiffTree()] = Exit(0,
                                   "A\tdcfs/foo_test.cc\n"
                                   "M\tdcfs/core.cc\n"
                                   "M\tdcfs/BUILD.bazel\n");
  ASSERT_OK_AND_ASSIGN(Report refused, Check(slice, OptionsOf(slice)));
  EXPECT_THAT(refused.reasons,
              Contains(HasSubstr("dcfs/core.cc, which is not a test file")));
}

// The tree is the tip's with code put back, and the tip builds: a target that
// does not build there fails for want of the code put back, whatever the error
// names; the report says the first error.
TEST(QuestionTest, ATargetThatFailsToBuildIsRedByBuildWhateverTheErrorNames) {
  ScriptedRunner runner = QuestionRunner();
  runner.test_results[kFirstSha] =
      Exit(1,
           "ERROR: /ws/dcfs/other.cc:3:10: Compiling dcfs/other.cc failed: "
           "(Exit 1): clang failed\n"
           "dcfs/other.cc:3:10: error: no member named 'Bar' in 'Foo'\n"
           "//dcfs:foo_test                FAILED TO BUILD\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, QuestionOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_build, ElementsAre("//dcfs:foo_test"));
  EXPECT_THAT(FormatReport(report),
              HasSubstr("red by build: //dcfs:foo_test: ERROR: "
                        "/ws/dcfs/other.cc:3:10: Compiling dcfs/other.cc"));
  // A slice of tests wants the error to name something of its own.
  ScriptedRunner slice = HappyRunner();
  slice.test_results[kFirstSha] = runner.test_results[kFirstSha];
  ASSERT_OK_AND_ASSIGN(Report named, Check(slice, OptionsOf(slice)));
  EXPECT_FALSE(named.Accepted());
}

// Shapes the BUILD file of a slice of tests may not have are the tip's own in a
// question: a new rule that is no test, an edited rule, a new test, with no
// refusal and no retry without BUILD files.
// A test whose only change is an attribute in its BUILD statement (no case
// added or changed) holds nothing of the range: the question does not run it,
// so it is neither counted as a red nor refused.
TEST(QuestionTest, ATestWhoseOnlyChangeIsABuildAttributeIsNotRunNorJudged) {
  ScriptedRunner runner = NewTargetRunner();
  runner.answers[kQueryDcfs] = Exit(0, "");
  FileRule edited = OldTest();
  edited.others = {{"size", "\"small\"", "[small]"}};
  ScriptBuildFile(runner, kParentSha, "dcfs", {OldTest()});
  ScriptBuildFile(runner, kFirstSha, "dcfs",
                  {edited, NewTest("new_test", kThirdSliceLine)});
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:new_test                FAILED in 1s\n"
           "//dcfs:old_test                PASSED in 1s\n");
  Options options = OptionsOf(runner);
  options.question_mode = true;
  options.required_files = {"dcfs/testdata/new_case.cfg", "dcfs/BUILD.bazel"};
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  // It is not even run: nothing of the range is in it to be shown failing.
  EXPECT_THAT(report.ran, ElementsAre("//dcfs:new_test"));
  EXPECT_THAT(report.red_by_case, ElementsAre("//dcfs:new_test"));
  EXPECT_THAT(report.reasons, IsEmpty());
  EXPECT_THAT(report.passed_with_cases, IsEmpty());
  EXPECT_THAT(report.red_uncounted, IsEmpty());
}

TEST(QuestionTest, ABuildFileIsAtTheTipWhateverItAddsOrEdits) {
  ScriptedRunner runner = NewTargetRunner();
  runner.answers[kQueryDcfs] = Exit(0, "");
  FileRule lib = {.kind = "cc_library",
                  .name = "lib",
                  .others = {{"copts", "[\"-O2\"]", "[-O2]"}},
                  .line = kSliceLine};
  FileRule edited = lib;
  edited.others = {{"copts", "[\"-O0\"]", "[-O0]"}};
  FileRule added = {
      .kind = "cc_binary", .name = "tool", .line = kLaterSliceLine};
  ScriptBuildFile(runner, kParentSha, "dcfs", {OldTest(), lib});
  ScriptBuildFile(
      runner, kFirstSha, "dcfs",
      {OldTest(), edited, added, NewTest("new_test", kThirdSliceLine)});
  runner.test_results[kFirstSha] =
      Exit(1,
           "ERROR: no such target '//dcfs:tool.cc'\n"
           "//dcfs:new_test                FAILED TO BUILD\n");
  Options options = OptionsOf(runner);
  options.question_mode = true;
  options.required_files = {"dcfs/testdata/new_case.cfg", "dcfs/BUILD.bazel"};
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_build, ElementsAre("//dcfs:new_test"));
  // The check of a slice refuses the edited rule.
  ScriptedRunner slice = NewTargetRunner();
  ScriptBuildFile(slice, kParentSha, "dcfs", {OldTest(), lib});
  ScriptBuildFile(slice, kFirstSha, "dcfs", {OldTest(), edited, NewTest()});
  ASSERT_OK_AND_ASSIGN(Report refused, Check(slice, OptionsOf(slice)));
  EXPECT_THAT(refused.reasons,
              Contains(HasSubstr("//dcfs:lib (cc_library) is changed")));
}

// What Bazel printed for a package that does not load on the tree of lane 68's
// range with its macros put back (a real run, 2026-12-13, package renamed).
constexpr char kRealLoadError[] =
    "ERROR: Traceback (most recent call last):\n"
    "\tFile \"/ws/dcfs/refusals_test.bzl\", line 13, column 6, in <toplevel>\n"
    "\t\t\"expected_skips_args\",\n"
    "Error: file '//dcfs:refusals.bzl' does not contain symbol "
    "'expected_skips_args'\n"
    "ERROR: error loading package 'dcfs': initialization of module "
    "'dcfs/refusals_test.bzl' failed\n";

// A package that does not load on the tree fails for want of the code put back,
// as a compile error does: its required targets are red by build, with the line
// of the error and not the traceback header, and nothing is run for them.
TEST(QuestionTest, APackageThatDoesNotLoadIsRedByBuildNotARefusal) {
  ScriptedRunner runner = QuestionRunner();
  runner.answers[kQueryDcfs] = Exit(1, kRealLoadError);
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, QuestionOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_build, ElementsAre("//dcfs:foo_test"));
  EXPECT_THAT(FormatReport(report),
              HasSubstr("red by build: //dcfs:foo_test: Error: file "
                        "'//dcfs:refusals.bzl' does not contain symbol "
                        "'expected_skips_args'"));
  EXPECT_THAT(BazelTests(runner), IsEmpty());
  EXPECT_EQ(LastCheckout(runner), "git checkout -q step-x");
}

// A failure of the query that says nothing of the tree (the admission tool, a
// key, a server that died) is no verdict, not a red and not a refusal.
TEST(QuestionTest, AQueryThatFailsForAnotherReasonIsNoVerdict) {
  ScriptedRunner runner = QuestionRunner();
  runner.answers[kQueryDcfs] =
      Exit(1, "ERROR: PERMISSION_DENIED: Missing API key\n");
  EXPECT_THAT(Check(runner, QuestionOptions(runner)),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("bazel query")));
  EXPECT_EQ(LastCheckout(runner), "git checkout -q step-x");
}

// What Bazel printed when lane 69's range had MODULE.bazel put back: a build
// that fails in analysis, with no "FAILED TO BUILD" line for any target (the
// gate's own log of that run, 2026-12-13, under --keep_going, verbatim).
constexpr char kRealAnalysisError[] =
    "ERROR: no such package '@@[unknown repo 'zlib' requested from @@]//': The "
    "repository '@@[unknown repo 'zlib' requested from @@]' could not be "
    "resolved: No repository visible as '@zlib' from main repository\n"
    "ERROR: "
    "/home/russ/Sources/dircachefs/lanes/lane-29/tools/BUILD.bazel:1800:9: in "
    "genquery rule //tools:test_graph: errors were encountered while computing "
    "transitive closure of the scope: no such package '@@[unknown repo 'zlib' "
    "requested from @@]//': The repository '@@[unknown repo 'zlib' requested "
    "from @@]' could not be resolved: No repository visible as '@zlib' from "
    "main repository\n"
    "ERROR: "
    "/home/russ/Sources/dircachefs/lanes/lane-29/tools/BUILD.bazel:1800:9: "
    "Analysis of target '//tools:test_graph' (config: 91fa2f2) failed\n"
    "ERROR: "
    "/home/russ/Sources/dircachefs/lanes/lane-29/test/qemu/"
    "BUILD.bazel:5644:11: no such package '@@[unknown repo 'zlib' requested "
    "from @@]//': The repository '@@[unknown repo 'zlib' requested from @@]' "
    "could not be resolved: No repository visible as '@zlib' from main "
    "repository and referenced by '//test/qemu:gzip_unpacked_size_lib'\n"
    "ERROR: "
    "/home/russ/Sources/dircachefs/lanes/lane-29/test/qemu/BUILD.bazel:5700:8: "
    "no such package '@@[unknown repo 'zlib' requested from @@]//': The "
    "repository '@@[unknown repo 'zlib' requested from @@]' could not be "
    "resolved: No repository visible as '@zlib' from main repository and "
    "referenced by '//test/qemu:gzip_unpacked_size_test'\n";

TEST(QuestionTest, ATargetWhoseAnalysisFailsIsRedByBuild) {
  ScriptedRunner runner = QuestionRunner();
  runner.test_results[kFirstSha] = Exit(1, kRealAnalysisError);
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, QuestionOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_build, ElementsAre("//dcfs:foo_test"));
}

TEST(QuestionTest, ABuildThatFailsForAnotherReasonIsNoVerdict) {
  ScriptedRunner runner = QuestionRunner();
  runner.test_results[kFirstSha] =
      Exit(1, "ERROR: PERMISSION_DENIED: Missing API key\n");
  EXPECT_THAT(Check(runner, QuestionOptions(runner)),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("verdict")));
}

// With the macro landed first the package loads on the tree, and the range is
// judged.
TEST(QuestionTest, ThePackageLoadingOnTheTreeTheRangeIsJudged) {
  ScriptedRunner runner = QuestionRunner();
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, QuestionOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_FALSE(report.judged_nothing);
  EXPECT_THAT(runner.calls, Contains(kQueryDcfs));
}

// A required file no target on the tree owns: the question judged nothing.
TEST(QuestionTest, ARequiredFileNoTargetOwnsJudgesNothing) {
  ScriptedRunner runner = QuestionRunner();
  runner.graph = {TestRule("//dcfs:old_test")};
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, QuestionOptions(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_TRUE(report.judged_nothing);
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("no test target owns the test files")));
}

// A test whose run passes on the tree is no red of the code put back.
TEST(QuestionTest, ATargetThatPassesIsRefused) {
  ScriptedRunner runner = QuestionRunner();
  runner.test_results[kFirstSha] =
      Exit(0, "//dcfs:foo_test                PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, QuestionOptions(runner)));
  EXPECT_FALSE(report.Accepted());
}

// A Starlark test file in the range: the targets it makes have cases it may
// change, and the others are judged by their own. foo_b_test passes beside the
// Starlark file having run only an unchanged case: it passes honestly. (A slice
// of tests says its cases are unknown, and refuses.)
ScriptedRunner StarlarkBesideTestsRunner() {
  ScriptedRunner r =
      CaseVariantRunner(kNewCaseHunk, Failed("FooTest.New"), "FooTest.Old");
  r.answers[DiffTree()] = Exit(0,
                               "A\tdcfs/foo_test.cc\n"
                               "A\tdcfs/foo_test.bzl\n"
                               "M\tdcfs/BUILD.bazel\n");
  ScriptLoads(r, {"dcfs/foo_test.bzl"}, {"dcfs"});
  r.graph.push_back(TestRule("//dcfs:foo_analysis_test"));
  r.graph.push_back(TestRule("//dcfs:old_test"));
  ScriptDcfsRules(r, {OldTest()}, {OldTest(), FooAnalysisTest()});
  ScriptDcfsHunks(r, {Hunk(kSliceLine, kSliceLines)});
  r.answers[absl::StrCat("git show ", kFirstSha, ":dcfs/foo_test.bzl")] =
      Exit(0,
           "load(\"@bazel_skylib//lib:unittest.bzl\", \"unittest\")\n"
           "foo_test = unittest.make(_impl)\n");
  r.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_test                FAILED in 1s\n"
           "[  FAILED  ] FooTest.New (0 ms)\n"
           "//dcfs:foo_analysis_test       FAILED in 1s\n"
           "//dcfs:foo_b_test              PASSED in 1s\n");
  return r;
}

TEST(QuestionTest, AStarlarkTestFileLeavesTheOtherTargetsToTheirOwnCases) {
  ScriptedRunner runner = StarlarkBesideTestsRunner();
  Options options = OptionsOf(runner);
  options.question_mode = true;
  options.required_files = {"dcfs/foo_test.cc", "dcfs/foo_test.bzl",
                            "dcfs/BUILD.bazel"};
  runner.answers[kQueryDcfs] = Exit(0, "");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  ScriptedRunner slice = StarlarkBesideTestsRunner();
  ASSERT_OK_AND_ASSIGN(Report refused, Check(slice, OptionsOf(slice)));
  EXPECT_THAT(refused.reasons,
              Contains(HasSubstr("the slice changes a Starlark test file")));
}

// A Starlark test file among the required files has no label: the files and
// their labels stay together, so a .bzl before a test source does not shift
// the labels (it indexed past the end of them).
TEST(QuestionTest, AStarlarkFileBeforeATestSourceKeepsItsLabel) {
  ScriptedRunner runner = StarlarkBesideTestsRunner();
  runner.answers[DiffTree()] = Exit(0,
                                    "A\tdcfs/foo_test.bzl\n"
                                    "A\tdcfs/foo_test.cc\n"
                                    "M\tdcfs/BUILD.bazel\n");
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_test                FAILED TO BUILD\n"
           "//dcfs:foo_analysis_test       FAILED in 1s\n"
           "//dcfs:foo_b_test              PASSED in 1s\n");
  Options options = OptionsOf(runner);
  options.question_mode = true;
  options.required_files = {"dcfs/foo_test.bzl", "dcfs/foo_test.cc",
                            "dcfs/BUILD.bazel"};
  runner.answers[kQueryDcfs] = Exit(0, "");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_build, Contains("//dcfs:foo_test"));
}

// A Starlark file in the middle of four required files: the files after it
// keep their own labels (the one before and the two after).
TEST(QuestionTest, AStarlarkFileInTheMiddleOfFourRequiredFilesKeepsTheLabels) {
  ScriptedRunner runner = StarlarkBesideTestsRunner();
  runner.answers[DiffTree()] = Exit(0,
                                    "A\tdcfs/foo_test.cc\n"
                                    "A\tdcfs/foo_test.bzl\n"
                                    "A\tdcfs/testdata/new_case.cfg\n"
                                    "M\tdcfs/BUILD.bazel\n");
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_test                FAILED TO BUILD\n"
           "//dcfs:foo_analysis_test       FAILED in 1s\n"
           "//dcfs:foo_b_test              PASSED in 1s\n");
  Options options = OptionsOf(runner);
  options.question_mode = true;
  options.required_files = {"dcfs/foo_test.cc", "dcfs/foo_test.bzl",
                            "dcfs/testdata/new_case.cfg", "dcfs/BUILD.bazel"};
  runner.answers[kQueryDcfs] = Exit(0, "");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_build, Contains("//dcfs:foo_test"));
}

// dcfs/foo_test.cc of QuestionRunner as the range changes it: `hunk` of its
// diff, over `source`.
void ScriptFooTestCases(ScriptedRunner &runner, std::string_view hunk,
                        std::string_view source) {
  runner.answers[DiffTree()] = Exit(0,
                                    "M\tdcfs/foo_test.cc\n"
                                    "M\tdcfs/BUILD.bazel\n");
  runner
      .answers[absl::StrCat("git -c core.quotePath=false diff-tree -p -U0 "
                            "--no-commit-id --no-renames --root ",
                            kFirstSha, " -- dcfs/foo_test.cc")] =
      Exit(0, absl::StrCat("diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n",
                           hunk));
  runner.answers[absl::StrCat("git show ", kFirstSha, ":dcfs/foo_test.cc")] =
      Exit(0, std::string(source));
}

// A test file the range edits, as `git diff-tree -p` and `git show` print it.
void ScriptEdit(ScriptedRunner &runner, std::string_view file,
                std::string_view hunk, std::string_view source,
                std::string_view before = "") {
  if (!before.empty()) {
    runner.answers[absl::StrCat("git show ", kFirstSha, "^:", file)] =
        Exit(0, std::string(before));
  }
  runner.answers[absl::StrCat(
      "git -c core.quotePath=false diff-tree -p -U0 --no-commit-id "
      "--no-renames --root ",
      kFirstSha, " -- ", file)] =
      Exit(0, absl::StrCat("diff --git a/", file, " b/", file, "\n", hunk));
  runner.answers[absl::StrCat("git show ", kFirstSha, ":", file)] =
      Exit(0, std::string(source));
}

// A question over `file`, an existing test of target `name` that only another
// package's new source (a dependency) keeps from building.
ScriptedRunner EditedTestRunner(std::string_view file, std::string_view name,
                                bool names_target = false) {
  ScriptedRunner r = QuestionRunner();
  r.answers[DiffTree()] =
      Exit(0, absl::StrCat("M\t", file, "\nM\tdcfs/BUILD.bazel\n"));
  r.graph = {
      TestRule(absl::StrCat("//dcfs:", name),
               {absl::StrCat("//dcfs:", file.substr(file.rfind('/') + 1))})};
  // An error of the library only, or one that also names the test's own file.
  r.test_results[kFirstSha] = Exit(
      1, absl::StrCat("ERROR: /ws/dcfs/BUILD.bazel:3:1: no such target "
                      "'//dcfs:new.cc': target 'new.cc' not declared in "
                      "package 'dcfs'\n",
                      names_target ? absl::StrCat("ERROR: /ws/", file,
                                                  ":1:1: Compiling ", file,
                                                  " failed: (Exit 1): clang\n",
                                                  file, ":1:1: error: boom\n")
                                   : "",
                      "//dcfs:", name, "                FAILED TO BUILD\n"));
  return r;
}

Options EditedTestOptions(const ScriptedRunner &runner, std::string_view file) {
  Options options = OptionsOf(runner);
  options.question_mode = true;
  options.required_files = {std::string(file), "dcfs/BUILD.bazel"};
  return options;
}

// (a) A shell test whose only edit is a comment holds no case of the range: it
// cannot build because a library lacks a new source, which is no red of it.
TEST(QuestionTest, ACommentEditOfAShellTestIsAChange) {
  // A shell file is compared byte for byte: a `#` line may be data (a heredoc).
  ScriptedRunner runner = EditedTestRunner("dcfs/x_test.sh", "x_test", true);
  ScriptEdit(runner, "dcfs/x_test.sh", "@@ -2 +2 @@\n-# old\n+# new\n",
             "# first\n# new\necho hi\n", "# first\n# old\necho hi\n");
  ASSERT_OK_AND_ASSIGN(
      Report report,
      Check(runner, EditedTestOptions(runner, "dcfs/x_test.sh")));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_build, ElementsAre("//dcfs:x_test"));
}

// ... a line of code of it, edited, is held; with an error of a dependency
// alone it is red only through that dependency: not counted either.
TEST(QuestionTest, ACodeEditOfAShellTestHeldButThroughADependencyIsNotCounted) {
  ScriptedRunner runner = EditedTestRunner("dcfs/x_test.sh", "x_test");
  ScriptEdit(runner, "dcfs/x_test.sh", "@@ -3 +3 @@\n-echo hi\n+echo ho\n",
             "# first\n# old\necho ho\n", "# first\n# old\necho hi\n");
  ASSERT_OK_AND_ASSIGN(
      Report report,
      Check(runner, EditedTestOptions(runner, "dcfs/x_test.sh")));
  EXPECT_FALSE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_uncounted, ElementsAre("//dcfs:x_test"));
  EXPECT_THAT(FormatReport(report),
              HasSubstr("red by build, but it is red through the error of a "
                        "dependency: not counted: //dcfs:x_test: through: "
                        "ERROR: /ws/dcfs/BUILD.bazel:3:1: no such target"));
}

// A code line of the shell test edited, with an error that names the test: red.
TEST(QuestionTest, ACodeEditOfAShellTestWhoseErrorNamesItIsCounted) {
  ScriptedRunner runner = EditedTestRunner("dcfs/x_test.sh", "x_test", true);
  ScriptEdit(runner, "dcfs/x_test.sh", "@@ -3 +3 @@\n-echo hi\n+echo ho\n",
             "# first\n# old\necho ho\n");
  ASSERT_OK_AND_ASSIGN(
      Report report,
      Check(runner, EditedTestOptions(runner, "dcfs/x_test.sh")));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_build, ElementsAre("//dcfs:x_test"));
}

// A tests-only commit changes a case, and the error names its test: the case
// the range changes makes the build red, though the file need not fail.
TEST(QuestionTest, AChangedCaseInATestsOnlyCommitMakesItsBuildRed) {
  ScriptedRunner runner =
      EditedTestRunner("dcfs/foo_test.cc", "foo_test", true);
  ScriptEdit(runner, "dcfs/foo_test.cc",
             "@@ -2 +2 @@\n-  Call(1);\n+  Call(2);\n",
             "TEST(FooTest, Old) {\n  Call(2);\n}\n");
  Options options = EditedTestOptions(runner, "dcfs/foo_test.cc");
  options.tests_only_files = {"dcfs/foo_test.cc"};
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_build, ElementsAre("//dcfs:foo_test"));
}

// (b) A tests-only commit edits a comment of a test source: that holds no case.
TEST(QuestionTest, ACommentEditInATestsOnlyCommitIsNoRed) {
  ScriptedRunner runner =
      EditedTestRunner("dcfs/foo_test.cc", "foo_test", true);
  ScriptEdit(runner, "dcfs/foo_test.cc", "@@ -1 +1 @@\n-// old\n+// new\n",
             "// new\nTEST(FooTest, Old) {\n}\n");
  Options options = EditedTestOptions(runner, "dcfs/foo_test.cc");
  options.tests_only_files = {"dcfs/foo_test.cc"};
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
  EXPECT_FALSE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_build, IsEmpty());
}

// A case the range changes, but an error that names only a dependency: the test
// is red through it, not counted, and the line says so.
TEST(QuestionTest, AChangedCaseThroughADependencysErrorIsNotCounted) {
  ScriptedRunner runner = EditedTestRunner("dcfs/foo_test.cc", "foo_test");
  ScriptEdit(runner, "dcfs/foo_test.cc",
             "@@ -2 +2 @@\n-  Call(1);\n+  Call(2);\n",
             "TEST(FooTest, Old) {\n  Call(2);\n}\n");
  ASSERT_OK_AND_ASSIGN(
      Report report,
      Check(runner, EditedTestOptions(runner, "dcfs/foo_test.cc")));
  EXPECT_FALSE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_uncounted, ElementsAre("//dcfs:foo_test"));
  EXPECT_THAT(FormatReport(report),
              HasSubstr("through: ERROR: /ws/dcfs/BUILD"));
}

// A Fixes-test target holds a case by its trailer, but the same naming rule
// applies: an error of a dependency alone does not make it red.
TEST(QuestionTest, AFixesTestThatOnlyAFailingDependencyBreaksIsRefused) {
  ScriptedRunner runner = EditedTestRunner("dcfs/foo_test.cc", "other_test");
  runner.answers[DiffTree()] = Exit(0, "M\tdcfs/BUILD.bazel\n");
  Options options = EditedTestOptions(runner, "dcfs/BUILD.bazel");
  options.fixes_test = {"//dcfs:other_test"};
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
  EXPECT_FALSE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("//dcfs:other_test did not fail at the first "
                                 "commit, though Fixes-test: names it")));
}

// With other changed files the Fixes-test target is judged with them: it holds
// a case by its trailer, but an error of a dependency alone does not make it
// red.
TEST(QuestionTest, AFixesTestBesideChangedFilesNeedsAnErrorThatNamesIt) {
  ScriptedRunner runner = EditedTestRunner("dcfs/foo_test.cc", "foo_test");
  ScriptEdit(runner, "dcfs/foo_test.cc", "@@ -1 +1 @@\n-// old\n+// new\n",
             "// new\nTEST(FooTest, Old) {\n}\n");
  runner.graph.push_back(
      TestRule("//dcfs:other_test", {"//dcfs:other_test.cc"}));
  runner.test_results[kFirstSha] =
      Exit(1,
           "ERROR: /ws/dcfs/BUILD.bazel:3:1: no such target '//dcfs:new.cc'\n"
           "//dcfs:foo_test                FAILED TO BUILD\n"
           "//dcfs:other_test              FAILED TO BUILD\n");
  Options options = EditedTestOptions(runner, "dcfs/foo_test.cc");
  options.fixes_test = {"//dcfs:other_test"};
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
  EXPECT_FALSE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_uncounted, Contains("//dcfs:other_test"))
      << FormatReport(report);
  // The same with an error that names it: its trailer makes it hold a case.
  runner.test_results[kFirstSha] =
      Exit(1,
           "ERROR: /ws/dcfs/BUILD.bazel:7:1: Compiling dcfs/other_test.cc "
           "failed: (Exit 1): clang failed: //dcfs:other_test\n"
           "dcfs/other_test.cc:1:1: error: expected a declaration\n"
           "//dcfs:foo_test                FAILED TO BUILD\n"
           "//dcfs:other_test              FAILED TO BUILD\n");
  ASSERT_OK_AND_ASSIGN(Report named, Check(runner, options));
  EXPECT_THAT(named.red_by_build, Contains("//dcfs:other_test"))
      << FormatReport(named);
}

// An added test counts through a dependency's error: a new test of new code
// cannot build without it.
TEST(QuestionTest, AnAddedTestThroughADependencysErrorIsCounted) {
  ScriptedRunner runner = EditedTestRunner("dcfs/foo_test.cc", "foo_test");
  runner.answers[DiffTree()] =
      Exit(0, "A\tdcfs/foo_test.cc\nM\tdcfs/BUILD.bazel\n");
  ASSERT_OK_AND_ASSIGN(
      Report report,
      Check(runner, EditedTestOptions(runner, "dcfs/foo_test.cc")));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_build, ElementsAre("//dcfs:foo_test"));
}

// The line printed is the error that names the target or its files, not the
// run's first error.
TEST(QuestionTest, TheErrorPrintedIsTheOneThatNamesTheTarget) {
  ScriptedRunner runner = QuestionRunner();
  ScriptFooTestCases(runner, "@@ -2 +2 @@\n-  Call(1);\n+  Call(2);\n",
                     "TEST(FooTest, Old) {\n  Call(2);\n}\n");
  runner.test_results[kFirstSha] =
      Exit(1,
           "ERROR: /ws/other/BUILD.bazel:1:1: Compiling other/x.cc failed: "
           "(Exit 1): clang failed\n"
           "other/x.cc:1:1: error: unknown type name 'Y'\n"
           "ERROR: /ws/dcfs/foo_test.cc:2:3: Compiling dcfs/foo_test.cc "
           "failed: (Exit 1): clang failed\n"
           "dcfs/foo_test.cc:2:3: error: use of undeclared identifier 'Call'\n"
           "//dcfs:foo_test                FAILED TO BUILD\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, QuestionOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(FormatReport(report),
              HasSubstr("red by build: //dcfs:foo_test: ERROR: "
                        "/ws/dcfs/foo_test.cc:2:3"));
}

// A target a tag filter excluded is not run: it is not named passed, and the
// refusal says so.
TEST(QuestionTest, ATargetTheTagFilterExcludedIsNotRunNotPassed) {
  ScriptedRunner runner = QuestionRunner();
  runner.test_results[kFirstSha] =
      Exit(0, "Executed 0 out of 1 test: 1 test passes.\n");
  Options options = QuestionOptions(runner);
  options.bazel_flags = {"--test_tag_filters=-no-remote-exec"};
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.at_first.passed, IsEmpty());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("//dcfs:foo_test was not run (excluded by "
                                 "the run's tag filter)")));
}

// A build that fails for the infrastructure (the executor), whatever the
// summary says, is no verdict: no dependent is red for it.
TEST(QuestionTest, AnInfrastructureFailureWithSummaryLinesIsNoVerdict) {
  ScriptedRunner runner = QuestionRunner();
  runner.test_results[kFirstSha] =
      Exit(1,
           "ERROR: /ws/dcfs/BUILD.bazel:9:1: Executing genrule //dcfs:g "
           "failed: remote executor unavailable\n"
           "//dcfs:foo_test                FAILED TO BUILD\n");
  EXPECT_THAT(Check(runner, QuestionOptions(runner)),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("verdict")));
}

// What a real clang run prints for a compile error of the tree.
constexpr char kClangError[] =
    "ERROR: /ws/dcfs/BUILD.bazel:5:8: Compiling dcfs/foo_test.cc failed: "
    "(Exit 1): clang failed: error executing CppCompile command\n"
    "dcfs/foo_test.cc:3:10: error: no member named 'Bar' in 'Foo'\n";

// A failed action says nothing of the tree when its reason is the
// infrastructure's: "Compiling ... failed" is how Bazel words any failed
// action.
TEST(QuestionTest, AFailedActionOfTheInfrastructureIsNoVerdict) {
  for (std::string_view reason :
       {"(Exit 34): Remote Execution Failure: UNAVAILABLE",
        "(Exit 34): DEADLINE_EXCEEDED", "RESOURCE_EXHAUSTED: disk",
        "Lost inputs: remote cache", "Exec failed due to IOException", "Killed",
        "(Exit 1): sandbox: mount failed"}) {
    ScriptedRunner runner = QuestionRunner();
    runner.test_results[kFirstSha] = Exit(
        1, absl::StrCat("ERROR: /ws/dcfs/BUILD.bazel:5:8: Compiling "
                        "dcfs/foo_test.cc failed: ",
                        reason, "\n//dcfs:foo_test        FAILED TO BUILD\n"));
    EXPECT_THAT(Check(runner, QuestionOptions(runner)),
                StatusIs(absl::StatusCode::kInternal, HasSubstr("verdict")))
        << reason;
  }
}

// A tree error beside a failed action of the infrastructure: no verdict (the
// failed action's dependents are red for the infrastructure, not the tree).
TEST(QuestionTest, ATreeErrorBesideAnInfrastructureFailureIsNoVerdict) {
  ScriptedRunner runner = QuestionRunner();
  runner.test_results[kFirstSha] = Exit(
      1, absl::StrCat(kClangError,
                      "ERROR: /ws/dcfs/BUILD.bazel:9:8: Compiling dcfs/b.cc "
                      "failed: (Exit 34): Remote Execution Failure: "
                      "UNAVAILABLE\n//dcfs:foo_test        FAILED TO BUILD\n"));
  EXPECT_THAT(Check(runner, QuestionOptions(runner)),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("verdict")));
}

// The tree-or-infrastructure verdict is per failed action: an action that
// fails for an unknown reason is no verdict, though a failing test's log
// prints a Traceback.
TEST(QuestionTest, AnUnknownActionFailureBesideATestLogTracebackIsNoVerdict) {
  ScriptedRunner runner = QuestionRunner();
  runner.test_results[kFirstSha] =
      Exit(1,
           "ERROR: /ws/dcfs/BUILD.bazel:5:8: Compiling dcfs/foo_test.cc "
           "failed: (Exit 1): sandbox: mount failed\n"
           "//dcfs:foo_test                FAILED TO BUILD\n"
           "FAIL: //dcfs:py_test (Exit 1) (see /ws/test.log)\n"
           "==================== Test output for //dcfs:py_test:\n"
           "Traceback (most recent call last):\n"
           "  File \"/ws/dcfs/py_test.py\", line 3, in test_a\n"
           "AssertionError\n"
           "================================================================"
           "================\n");
  EXPECT_THAT(Check(runner, QuestionOptions(runner)),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("verdict")));
}

// A real compiler error is the tree's even when a failing test's log prints
// words of the infrastructure (a gtest name with "Killed", an absl status).
TEST(QuestionTest, ACompilerErrorBesideAFailingTestLogOfKilledIsRed) {
  ScriptedRunner runner = QuestionRunner();
  runner.test_results[kFirstSha] = Exit(
      1, absl::StrCat(
             kClangError, "//dcfs:foo_test                FAILED TO BUILD\n",
             "FAIL: //dcfs:fsck_test (Exit 1) (see /ws/test.log)\n"
             "==================== Test output for //dcfs:fsck_test:\n"
             "[ RUN      ] FsckMainTest.AFindmntKilledBySignalIsNotTrusted\n"
             "dcfs/fsck_test.cc:40: Failure\n"
             "ERROR: findmnt failed: UNAVAILABLE: no mount table\n"
             "[  FAILED  ] FsckMainTest.AFindmntKilledBySignalIsNotTrusted\n"
             "================================================================"
             "================\n"));
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, QuestionOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_build, ElementsAre("//dcfs:foo_test"));
}

// What Bazel printed for the whole analysis failure of the B range (a real run,
// 2026-12-13): the ERROR lines, the warnings and its summary lines.
constexpr char kRealAnalysisRun[] =
    "ERROR: no such package '@@[unknown repo 'zlib' requested from @@]//': The "
    "repository '@@[unknown repo 'zlib' requested from @@]' could not be "
    "resolved: No repository visible as '@zlib' from main repository\n"
    "ERROR: /ws/tools/BUILD.bazel:1800:9: in genquery rule //tools:test_graph: "
    "errors were encountered while computing transitive closure of the scope: "
    "no such package '@@[unknown repo 'zlib' requested from @@]//': The "
    "repository '@@[unknown repo 'zlib' requested from @@]' could not be "
    "resolved: No repository visible as '@zlib' from main repository\n"
    "ERROR: /ws/tools/BUILD.bazel:1800:9: Analysis of target "
    "'//tools:test_graph' (config: 91fa2f2) failed\n"
    "ERROR: /ws/test/qemu/BUILD.bazel:5644:11: no such package '@@[unknown "
    "repo 'zlib' requested from @@]//': The repository '@@[unknown repo 'zlib' "
    "requested from @@]' could not be resolved: No repository visible as "
    "'@zlib' from main repository and referenced by "
    "'//test/qemu:gzip_unpacked_size_lib'\n"
    "ERROR: /ws/test/qemu/BUILD.bazel:5700:8: no such package '@@[unknown repo "
    "'zlib' requested from @@]//': The repository '@@[unknown repo 'zlib' "
    "requested from @@]' could not be resolved: No repository visible as "
    "'@zlib' from main repository and referenced by "
    "'//test/qemu:gzip_unpacked_size_test'\n"
    "ERROR: /ws/tools/BUILD.bazel:1821:9: in genquery rule "
    "//tools:manual_test_graph: errors were encountered while computing "
    "transitive closure of the scope: no such package '@@[unknown repo 'zlib' "
    "requested from @@]//': The repository '@@[unknown repo 'zlib' requested "
    "from @@]' could not be resolved: No repository visible as '@zlib' from "
    "main repository\n"
    "ERROR: /ws/tools/BUILD.bazel:1821:9: Analysis of target "
    "'//tools:manual_test_graph' (config: 91fa2f2) failed\n"
    "WARNING: errors encountered while analyzing target "
    "'//test/qemu:gzip_unpacked_size_test', it will not be built.\n"
    "Analysis failed\n"
    "WARNING: errors encountered while analyzing target "
    "'//tools:test_needs_test', it will not be built.\n"
    "Analysis failed\n"
    "ERROR: command succeeded, but not all targets were analyzed\n"
    "ERROR: Build did NOT complete successfully\n";

// What Bazel printed for a package that does not load: the Skipping error and
// the summary lines (a real run, 2026-12-13).
constexpr char kRealLoadRun[] =
    "ERROR: Traceback (most recent call last):\n"
    "	File \"/ws/test/qemu/refusals_test.bzl\", line 13, column 6, in "
    "<toplevel>\n"
    "		\"expected_skips_args\",\n"
    "Error: file '//test/qemu:refusals.bzl' does not contain symbol "
    "'expected_skips_args'\n"
    "WARNING: Target pattern parsing failed.\n"
    "ERROR: Skipping '//test/qemu:run_qemu_skips_test': error loading package "
    "'test/qemu': initialization of module 'test/qemu/refusals_test.bzl' "
    "failed\n"
    "ERROR: command succeeded, but there were errors parsing the target "
    "pattern\n"
    "ERROR: Build did NOT complete successfully\n"
    "ERROR: No test targets were found, yet testing was requested\n";

// The summary and secondary lines of Bazel are no failed action: an analysis
// failure and a package that does not load are the tree's, so a test whose
// build they stop is red, not "no verdict".
TEST(QuestionTest, TheSummaryLinesOfARealAnalysisFailureAreNoAction) {
  for (std::string_view run : {kRealAnalysisRun, kRealLoadRun}) {
    ScriptedRunner runner = QuestionRunner();
    runner.test_results[kFirstSha] = Exit(1, std::string(run));
    ASSERT_OK_AND_ASSIGN(Report report, Check(runner, QuestionOptions(runner)));
    EXPECT_TRUE(report.Accepted()) << FormatReport(report);
    EXPECT_THAT(report.red_by_build, ElementsAre("//dcfs:foo_test"));
  }
}

constexpr size_t kUnittestRule = 70;

// Python's unittest prints 70 equal signs before each failure it reports inside
// a test log: only Bazel's line of exactly 80 closes the log, so the log's
// `ERROR: test_x (mod.Case.test_x)` starts no failed action.
TEST(QuestionTest, AUnittestFailureInsideATestLogIsNoAction) {
  ScriptedRunner runner = QuestionRunner();
  runner.test_results[kFirstSha] = Exit(
      1, absl::StrCat(kClangError,
                      "//dcfs:foo_test                FAILED TO BUILD\n",
                      "FAIL: //dcfs:py_test (Exit 1) (see /ws/test.log)\n"
                      "==================== Test output for //dcfs:py_test:\n"
                      "F\n",
                      std::string(kUnittestRule, '='),
                      "\nERROR: test_x (mod.Case.test_x)\n",
                      std::string(kUnittestRule, '-'),
                      "\nAssertionError: 1 != 2\n\nRan 1 test in 0.001s\n\n"
                      "FAILED (failures=1)\n",
                      std::string(kBazelRule, '='), "\n"));
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, QuestionOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_build, ElementsAre("//dcfs:foo_test"));
}

// A `#` inside a shell word starts no comment: `echo a#b one` changes with
// `echo a#b two`.
TEST(QuestionTest, AHashInsideAShellWordIsCode) {
  ScriptedRunner runner = EditedTestRunner("dcfs/x_test.sh", "x_test", true);
  ScriptEdit(runner, "dcfs/x_test.sh",
             "@@ -1 +1 @@\n-echo a#b one\n+echo a#b two\n", "echo a#b two\n",
             "echo a#b one\n");
  ASSERT_OK_AND_ASSIGN(
      Report report,
      Check(runner, EditedTestOptions(runner, "dcfs/x_test.sh")));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
}

// Bazel's own wording of the secondary line after a package error is no failed
// action either.
TEST(QuestionTest, ThePackageInErrorLineIsNoAction) {
  ScriptedRunner runner = QuestionRunner();
  runner.test_results[kFirstSha] = Exit(
      1,
      "ERROR: /ws/dcfs/BUILD.bazel:3:1: no such target '//dcfs:new.cc': "
      "target 'new.cc' not declared in package 'dcfs'\n"
      "ERROR: Target '//dcfs:foo_test' contains an error and its package is "
      "in error\n"
      "//dcfs:foo_test                FAILED TO BUILD\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, QuestionOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
}

// The other way: foo_test.cc is the product commit's test, and foo_test.bzl a
// harness commit's. //dcfs:foo_test reads both (every owner of the package
// reads the .bzl), but the .bzl is the case source of the targets of its own
// rule alone: foo_test's case source is foo_test.cc, uncounted, so its red is
// not counted, and a rule that took the .bzl for its source would count it.
TEST(QuestionTest, AProductCommitsCcTestReadingAHarnessBzlIsStillNotCounted) {
  ScriptedRunner runner = StarlarkBesideTestsRunner();
  runner.answers[kQueryDcfs] = Exit(0, "");
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_analysis_test       FAILED in 1s\n"
           "//dcfs:foo_test                FAILED in 1s\n"
           "[  FAILED  ] FooTest.New (0 ms)\n");
  Options options = OptionsOf(runner);
  options.question_mode = true;
  options.required_files = {"dcfs/foo_test.bzl", "dcfs/foo_test.cc",
                            "dcfs/BUILD.bazel"};
  options.tests_only_files = {"dcfs/foo_test.cc"};
  options.uncounted_files = {"dcfs/foo_test.cc"};
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
  EXPECT_THAT(report.red_uncounted, Contains("//dcfs:foo_test"))
      << FormatReport(report);
  EXPECT_THAT(report.red_by_case, Not(Contains("//dcfs:foo_test")))
      << FormatReport(report);
  EXPECT_THAT(report.red_uncounted, Not(Contains("//dcfs:foo_analysis_test")))
      << FormatReport(report);
}

// A Starlark test file is the case source of the targets of the rules it
// defines only: a harness test that merely reads it (every owner does) still
// counts when it fails, though the *_test.bzl is a product commit's.
TEST(QuestionTest, AHarnessTestThatOnlyReadsAProductCommitsBzlStillCounts) {
  ScriptedRunner runner = StarlarkBesideTestsRunner();
  runner.answers[kQueryDcfs] = Exit(0, "");
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_analysis_test       FAILED in 1s\n"
           "//dcfs:old_test                FAILED in 1s\n"
           "//dcfs:foo_test                FAILED in 1s\n"
           "[  FAILED  ] FooTest.New (0 ms)\n");
  Options options = OptionsOf(runner);
  options.question_mode = true;
  // dcfs/foo_test.cc is a harness commit's test source; every owner reads the
  // product commit's foo_test.bzl, which is the case source of the targets of
  // its own rule alone.
  options.required_files = {"dcfs/foo_test.bzl", "dcfs/foo_test.cc",
                            "dcfs/BUILD.bazel"};
  options.tests_only_files = {"dcfs/foo_test.bzl"};
  options.uncounted_files = {"dcfs/foo_test.bzl"};
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
  EXPECT_THAT(report.red_uncounted, Contains("//dcfs:foo_analysis_test"));
  EXPECT_THAT(report.red_by_case, Contains("//dcfs:foo_test"))
      << FormatReport(report);
  // //dcfs:old_test is no dependent of the rule: a question does not even run
  // it (its only changed read is the .bzl), so nothing of it is judged.
  EXPECT_THAT(report.ran, Not(Contains("//dcfs:old_test")));
  EXPECT_THAT(report.red_uncounted, Not(Contains("//dcfs:old_test")))
      << FormatReport(report);
}

// The harness question put back a .bzl the range adds, so the tip's BUILD file
// loads a file that is not there. Bazel's text (verbatim for the first line, a
// real run of 2026-12-14), with the summary lines that follow it, is a load
// failure of the tree: red by build for a test the range adds, and not counted
// for one that holds no case of the range.
constexpr char kRealLoadFailure[] =
    "ERROR: error loading package 'test/qemu': cannot load "
    "'//test/qemu:host_tools.bzl': no such file\n"
    "ERROR: Couldn't start the build. Unable to run tests\n"
    "FAILED: Build did NOT complete successfully (0 packages loaded)\n";

TEST(QuestionTest, ALoadFailureOfAPutBackFileIsRedByBuildForAnAddedTest) {
  for (std::string_view run :
       {kRealLoadFailure,
        "ERROR: /ws/test/qemu/BUILD.bazel:1:6: Label "
        "'//test/qemu:host_tools.bzl' is invalid because 'test/qemu' is not a "
        "package\n"
        "ERROR: Every .bzl file must have a corresponding package, but "
        "'//test/qemu:host_tools.bzl' does not have one\n"
        "ERROR: Couldn't start the build. Unable to run tests\n",
        // What Bazel 9 printed for the idle-time-travel range under the
        // harness question (a real run, 2026-12-14; paths shortened): a BUILD
        // file calling a macro with arguments the put-back .bzl lacks.
        "WARNING: For repository 'platforms', the root module requires module "
        "version platforms@1.0.0, but got platforms@1.1.0 in the resolved "
        "dependency graph.\n"
        "ERROR: Traceback (most recent call last):\n"
        "\tFile \"/ws/test/qemu/BUILD.bazel\", line 3562, column 10, in "
        "<toplevel>\n"
        "\t\tqemu_test(\n"
        "\tFile \"/ws/test/qemu/qemu_test.bzl\", line 342, column 5, in "
        "qemu_test\n"
        "\t\tdef qemu_test(\n"
        "Error: qemu_test() got unexpected keyword arguments: time_travel, "
        "uml_sanitizers\n"
        "WARNING: Target pattern parsing failed.\n"
        "ERROR: Skipping '//test/qemu:idle_long_test_uml': no such target "
        "'//test/qemu:idle_long_test_uml': target 'idle_long_test_uml' not "
        "declared in package 'test/qemu' defined by /ws/test/qemu/BUILD.bazel\n"
        "ERROR: command succeeded, but there were errors parsing the target "
        "pattern\n"
        "ERROR: Build did NOT complete successfully\n"}) {
    ScriptedRunner runner = QuestionRunner();
    runner.test_results[kFirstSha] = Exit(1, std::string(run));
    ASSERT_OK_AND_ASSIGN(Report report, Check(runner, QuestionOptions(runner)));
    EXPECT_TRUE(report.Accepted()) << FormatReport(report);
    EXPECT_THAT(report.red_by_build, ElementsAre("//dcfs:foo_test"));
  }
}

// The package query of a question's target fails the same way: the Traceback of
// a macro called with arguments the put-back .bzl lacks, and Bazel's own
// closing line of the query. The target is red by build, with nothing run.
TEST(QuestionTest, ATracebackOfAFailedPackageQueryIsRedByBuild) {
  ScriptedRunner runner = QuestionRunner();
  runner.answers[kQueryDcfs] = Exit(
      1,
      "ERROR: Traceback (most recent call last):\n"
      "\tFile \"/ws/dcfs/BUILD.bazel\", line 3562, column 10, in <toplevel>\n"
      "\t\tqemu_test(\n"
      "Error: qemu_test() got unexpected keyword arguments: time_travel\n"
      "ERROR: Evaluation of query \"kind(rule, //dcfs:*)\" failed: errors "
      "were encountered while computing transitive closure\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, QuestionOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_build, ElementsAre("//dcfs:foo_test"));
  EXPECT_THAT(BazelTests(runner), IsEmpty());
}

// What the package query printed for Main's async-io range under the product
// question (its stderr, no credential lines): a harmless warning first, then
// the tree's own load error.
constexpr int kQueryFailed = 7;  // Bazel's exit of a failed query

constexpr char kRealQueryStderr[] =
    "WARNING: For repository 'platforms', the root module requires module "
    "version platforms@1.0.0, but got platforms@1.1.0 in the resolved "
    "dependency graph.\n"
    "ERROR: Traceback (most recent call last):\n"
    "Error: file '//third_party/xfstests:helpers.bzl' does not contain symbol "
    "'XFSTESTS_AIO_DIO_REGRESS'\n"
    "ERROR: package contains errors: test/qemu: Traceback (most recent call "
    "last):\n"
    "Error: file '//third_party/xfstests:helpers.bzl' does not contain symbol "
    "'XFSTESTS_AIO_DIO_REGRESS'\n"
    "ERROR: Evaluation of query \"//test/qemu:*\" failed\n";

TEST(QuestionTest, ARealFailedOwnerQueryIsRedByBuildForThePackage) {
  ScriptedRunner runner = QuestionRunner();
  runner.answers[kQueryDcfs] = Exit(kQueryFailed, kRealQueryStderr);
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, QuestionOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_build, ElementsAre("//dcfs:foo_test"));
  EXPECT_THAT(FormatReport(report), HasSubstr("XFSTESTS_AIO_DIO_REGRESS"));
}

// An infrastructure failure of the query is no verdict, and the status quotes
// the first ERROR line, not the harmless warning that came first.
TEST(QuestionTest, ANoVerdictOfAQueryQuotesTheFirstErrorLine) {
  ScriptedRunner runner = QuestionRunner();
  runner.answers[kQueryDcfs] = Exit(
      kQueryFailed,
      "WARNING: For repository 'platforms', the root module requires module "
      "version platforms@1.0.0\n"
      "ERROR: Remote Execution Failure: UNAVAILABLE\n");
  absl::StatusOr<Report> report = Check(runner, QuestionOptions(runner));
  ASSERT_FALSE(report.ok());
  EXPECT_THAT(report.status(), StatusIs(absl::StatusCode::kInternal,
                                        AllOf(HasSubstr("UNAVAILABLE"),
                                              Not(HasSubstr("platforms")))));
}

// The harness question of the idle-time-travel range, as real Bazel printed it
// (two runs, 2026-12-14; the package test/qemu is shortened to dcfs): the load
// of test/qemu fails, each target that Bazel was asked for gets a Skipping line
// or none at all, and the run ends with its summary lines.
constexpr char kRealHarnessLoadRun[] =
    "ERROR: Traceback (most recent call last):\n"
    "\tFile \"/ws/dcfs/BUILD.bazel\", line 3562, column 10, in "
    "<toplevel>\n"
    "\t\tqemu_test(\n"
    "\tFile \"/ws/dcfs/qemu_test.bzl\", line 342, column 5, in "
    "qemu_test\n"
    "\t\tdef qemu_test(\n"
    "Error: qemu_test() got unexpected keyword arguments: time_travel, "
    "uml_sanitizers\n"
    "WARNING: Target pattern parsing failed.\n"
    "ERROR: Skipping '//dcfs:other_test': no such target "
    "'//dcfs:other_test': target 'other_test' not declared in package 'dcfs' "
    "defined by /ws/dcfs/BUILD.bazel\n"
    "ERROR: command succeeded, but there were errors parsing the target "
    "pattern\n"
    "ERROR: Build did NOT complete successfully\n"
    "ERROR: No test targets were found, yet testing was requested\n";

constexpr char kRealHarnessBzlTraceRun[] =
    "ERROR: Traceback (most recent call last):\n"
    "\tFile \"/ws/dcfs/refusals_test.bzl\", line 22, column 6, in <toplevel>\n"
    "\t\t\"qemu_test_targets\",\n"
    "Error: file '//dcfs:refusals.bzl' does not contain symbol "
    "'qemu_test_targets'\n"
    "WARNING: Target pattern parsing failed.\n"
    "ERROR: Skipping '//dcfs:other_test': error loading package 'dcfs': cannot "
    "load '//dcfs:host_tools.bzl': no such file\n"
    "ERROR: command succeeded, but there were errors parsing the target "
    "pattern\n"
    "ERROR: Build did NOT complete successfully\n";

// A target Bazel names no Skipping line for (the one the failing .bzl defines)
// is still of the package that does not load: red by build.
TEST(QuestionTest, ARealLoadTracebackIsRedByBuildForEveryTargetOfItsPackage) {
  for (std::string_view run : {kRealHarnessLoadRun, kRealHarnessBzlTraceRun}) {
    ScriptedRunner runner = EditedTestRunner("dcfs/foo_test.cc", "foo_test");
    ScriptEdit(runner, "dcfs/foo_test.cc",
               "@@ -2 +2 @@\n-  Call(1);\n+  Call(2);\n",
               "TEST(FooTest, Old) {\n  Call(2);\n}\n");
    runner.test_results[kFirstSha] = Exit(1, std::string(run));
    ASSERT_OK_AND_ASSIGN(
        Report report,
        Check(runner, EditedTestOptions(runner, "dcfs/foo_test.cc")));
    EXPECT_TRUE(report.Accepted()) << FormatReport(report);
    EXPECT_THAT(report.red_by_build, ElementsAre("//dcfs:foo_test"));
  }
}

// The load failure of ANOTHER package must not redden a target: a parent of the
// failing package, the package a callee's frame is in, or a path of another
// workspace that has the same directory inside. A "through a dependency"
// failure is not counted, and no target is red by build.
void ExpectNotReddenedBy(std::string_view run) {
  ScriptedRunner runner = EditedTestRunner("dcfs/foo_test.cc", "foo_test");
  ScriptEdit(runner, "dcfs/foo_test.cc",
             "@@ -2 +2 @@\n-  Call(1);\n+  Call(2);\n",
             "TEST(FooTest, Old) {\n  Call(2);\n}\n");
  runner.test_results[kFirstSha] = Exit(1, std::string(run));
  ASSERT_OK_AND_ASSIGN(
      Report report,
      Check(runner, EditedTestOptions(runner, "dcfs/foo_test.cc")));
  EXPECT_THAT(report.red_by_build, IsEmpty()) << run << FormatReport(report);
}

TEST(QuestionTest, AFailedChildPackageDoesNotReddenItsParent) {
  ExpectNotReddenedBy(
      "ERROR: package contains errors: dcfs/sub: Traceback (most recent call "
      "last):\n"
      "Error: file '//dcfs/sub:x.bzl' does not contain symbol 'X'\n"
      "ERROR: Build did NOT complete successfully\n");
  ExpectNotReddenedBy(
      "ERROR: Traceback (most recent call last):\n"
      "\tFile \"/ws/dcfs/sub/BUILD.bazel\", line 3, column 1, in <toplevel>\n"
      "Error: boom\n"
      "ERROR: Build did NOT complete successfully\n");
}

TEST(QuestionTest, ACalleesPackageIsNotReddenedByItsCallersFailure) {
  // The BUILD file of other/ fails; its second frame is in dcfs/helpers.bzl,
  // which loads fine: dcfs is not the package that fails.
  ExpectNotReddenedBy(
      "ERROR: Traceback (most recent call last):\n"
      "\tFile \"/ws/other/BUILD.bazel\", line 3, column 1, in <toplevel>\n"
      "\tFile \"/ws/dcfs/helpers.bzl\", line 9, column 5, in helper\n"
      "Error: helper() got unexpected keyword arguments: x\n"
      "ERROR: Build did NOT complete successfully\n");
}

TEST(QuestionTest, APathOfAnotherWorkspaceIsNotThePackage) {
  ExpectNotReddenedBy(
      "ERROR: Traceback (most recent call last):\n"
      "\tFile \"/ext/repo/dcfs/BUILD.bazel\", line 3, column 1, in <toplevel>\n"
      "Error: boom\n"
      "ERROR: Build did NOT complete successfully\n");
}

// A test target of the same name whose kind changes and whose sources are
// replaced (sh_test of a .sh to cc_test of a .cc): in BASE's graph it reads the
// deleted .sh, so nothing there owns the new .cc, but on the question's tree
// its statement reads it. The deleted .sh needs no owner.
TEST(QuestionTest, ATestOfTheSameNameWhoseKindChangesOwnsTheNewSources) {
  ScriptedRunner runner = NewTargetRunner();
  runner.answers[DiffTree()] = Exit(0,
                                    "D\tdcfs/old_test.sh\n"
                                    "A\tdcfs/old_test.cc\n"
                                    "M\tdcfs/BUILD.bazel\n");
  runner.graph = {TestRule("//dcfs:old_test", {"//dcfs:old_test.sh"})};
  FileRule rewritten = {.kind = "cc_test",
                        .name = "old_test",
                        .srcs = std::vector<std::string>{"old_test.cc"}};
  FileRule before = {.kind = "sh_test",
                     .name = "old_test",
                     .srcs = std::vector<std::string>{"old_test.sh"}};
  ScriptBuildFile(runner, kParentSha, "dcfs", {before});
  ScriptBuildFile(runner, kFirstSha, "dcfs", {rewritten});
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:old_test                FAILED in 1s\n");
  runner.answers[kQueryDcfs] = Exit(0, "");
  Options options = OptionsOf(runner);
  options.question_mode = true;
  options.required_files = {"dcfs/old_test.cc", "dcfs/BUILD.bazel"};
  absl::StatusOr<Report> checked = Check(runner, options);
  ASSERT_TRUE(checked.ok()) << checked.status();
  Report report = *std::move(checked);
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_case, ElementsAre("//dcfs:old_test"))
      << FormatReport(report);
}

// A test statement the range changes owns the files it reads at the tip, not
// only those BASE's graph credits to it: a cc_test that gains a new .cc, an
// sh_test whose srcs switch to a new script.
ScriptedRunner ChangedStatementRunner(const FileRule &before,
                                      const FileRule &after,
                                      std::string_view diff) {
  ScriptedRunner runner = NewTargetRunner();
  runner.answers[DiffTree()] = Exit(0, std::string(diff));
  runner.graph = {TestRule("//dcfs:old_test", {"//dcfs:old_test.cc"})};
  ScriptBuildFile(runner, kParentSha, "dcfs", {before});
  ScriptBuildFile(runner, kFirstSha, "dcfs", {after});
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:old_test                FAILED in 1s\n");
  runner.answers[kQueryDcfs] = Exit(0, "");
  return runner;
}

Options ChangedStatementOptions(const ScriptedRunner &runner,
                                std::string_view source) {
  Options options = OptionsOf(runner);
  options.question_mode = true;
  options.required_files = {std::string(source), "dcfs/BUILD.bazel"};
  return options;
}

// ... also when BASE's graph already credits it with another changed file: an
// cc_test with data golden.txt, which the range edits, whose srcs switch to a
// new source holding a case.
TEST(QuestionTest, ATestKeepingAChangedDataFileStillOwnsItsNewSource) {
  ScriptedRunner runner = CaseVariantRunner(kNewCaseHunk, "", "FooTest.Old",
                                            kCaseSource, "dcfs/new_test.cc");
  runner.answers[kQueryDcfs] = Exit(0, "");
  runner.answers[DiffTree()] = Exit(0,
                                    "D\tdcfs/old_test.cc\n"
                                    "A\tdcfs/new_test.cc\n"
                                    "M\tdcfs/golden.txt\n"
                                    "M\tdcfs/BUILD.bazel\n");
  runner.graph = {TestRule("//dcfs:old_test", {"//dcfs:old_test.cc"},
                           {"//dcfs:golden.txt"})};
  FileRule before = {.kind = "cc_test",
                     .name = "old_test",
                     .srcs = std::vector<std::string>{"old_test.cc"},
                     .others = {{"data", "[\"golden.txt\"]", "[golden.txt]"}}};
  FileRule after = before;
  after.srcs = std::vector<std::string>{"new_test.cc"};
  ScriptBuildFile(runner, kParentSha, "dcfs", {before});
  ScriptBuildFile(runner, kFirstSha, "dcfs", {after});
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:old_test                FAILED in 1s\n");
  Options options = ChangedStatementOptions(runner, "dcfs/new_test.cc");
  options.required_files = {"dcfs/new_test.cc", "dcfs/golden.txt",
                            "dcfs/BUILD.bazel"};
  absl::StatusOr<Report> checked = Check(runner, options);
  ASSERT_TRUE(checked.ok()) << checked.status();
  Report report = *std::move(checked);
  EXPECT_THAT(report.cases_red, Contains("FooTest.New"))
      << FormatReport(report);
}

// A changed rule owns the changed files it reads of any kind, not only test
// sources: an sh_test that becomes a qemu_sh_test (its script unchanged) and
// gains a data file the range adds.
TEST(QuestionTest, AChangedTestOwnsANewDataFileItGains) {
  ScriptedRunner runner = ChangedStatementRunner(
      {.kind = "sh_test",
       .name = "old_test",
       .srcs = std::vector<std::string>{"old_test.sh"}},
      {.kind = "qemu_sh_test",
       .name = "old_test",
       .srcs = std::vector<std::string>{"old_test.sh"},
       .others = {{"data", "[\"testdata/new.txt\"]", "[testdata/new.txt]"}}},
      "A\tdcfs/testdata/new.txt\nM\tdcfs/BUILD.bazel\n");
  runner.graph = {TestRule("//dcfs:old_test", {"//dcfs:old_test.sh"})};
  Options options = ChangedStatementOptions(runner, "dcfs/testdata/new.txt");
  absl::StatusOr<Report> checked = Check(runner, options);
  ASSERT_TRUE(checked.ok()) << checked.status();
  Report report = *std::move(checked);
  // It is an owner and runs; a data file holds no case, so its failure is
  // judged like any other that holds none (not counted), not as "no owner".
  EXPECT_THAT(report.targets, Contains("//dcfs:old_test"))
      << FormatReport(report);
  EXPECT_THAT(report.ran, Contains("//dcfs:old_test")) << FormatReport(report);
}

TEST(QuestionTest, ATestThatGainsANewSourceOwnsIt) {
  ScriptedRunner runner = ChangedStatementRunner(
      {.kind = "cc_test",
       .name = "old_test",
       .srcs = std::vector<std::string>{"old_test.cc"}},
      {.kind = "cc_test",
       .name = "old_test",
       .srcs = std::vector<std::string>{"old_test.cc", "new_test.cc"}},
      "A\tdcfs/new_test.cc\nM\tdcfs/BUILD.bazel\n");
  Options options = ChangedStatementOptions(runner, "dcfs/new_test.cc");
  absl::StatusOr<Report> checked = Check(runner, options);
  ASSERT_TRUE(checked.ok()) << checked.status();
  Report report = *std::move(checked);
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_case, ElementsAre("//dcfs:old_test"))
      << FormatReport(report);
}

TEST(QuestionTest, AShellTestWhoseSrcsSwitchToANewScriptOwnsIt) {
  ScriptedRunner runner = ChangedStatementRunner(
      {.kind = "sh_test",
       .name = "old_test",
       .srcs = std::vector<std::string>{"old_test.cc"}},
      {.kind = "sh_test",
       .name = "old_test",
       .srcs = std::vector<std::string>{"new_test.sh"}},
      "D\tdcfs/old_test.cc\nA\tdcfs/new_test.sh\nM\tdcfs/BUILD.bazel\n");
  Options options = ChangedStatementOptions(runner, "dcfs/new_test.sh");
  absl::StatusOr<Report> checked = Check(runner, options);
  ASSERT_TRUE(checked.ok()) << checked.status();
  Report report = *std::move(checked);
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_case, ElementsAre("//dcfs:old_test"))
      << FormatReport(report);
}

// What Bazel printed for the C++ rewrite of toolchain_hermetic under the
// product question (its new files put back = deleted; a real run, 2026-12-14,
// paths shortened): every compile action fails for want of its input files,
// closing with "N input file(s) do not exist".
constexpr char kRealMissingInputsRun[] =
    "ERROR: /ws/tools/BUILD.bazel:1261:8: Compiling "
    "tools/toolchain_hermetic_test.cc failed: missing input file "
    "'//tools:toolchain_hermetic.h'\n"
    "ERROR: /ws/tools/BUILD.bazel:1243:11: Compiling "
    "tools/toolchain_hermetic.cc [for tool] failed: missing input file "
    "'//tools:toolchain_hermetic.cc'\n"
    "ERROR: /ws/tools/BUILD.bazel:1243:11: Compiling "
    "tools/toolchain_hermetic.cc [for tool] failed: missing input file "
    "'//tools:toolchain_hermetic.h'\n"
    "ERROR: /ws/tools/BUILD.bazel:1243:11: Compiling "
    "tools/toolchain_hermetic.cc failed: missing input file "
    "'//tools:toolchain_hermetic.cc'\n"
    "ERROR: /ws/tools/BUILD.bazel:1243:11: Compiling "
    "tools/toolchain_hermetic.cc failed: missing input file "
    "'//tools:toolchain_hermetic.h'\n"
    "ERROR: /ws/tools/BUILD.bazel:1243:11: Compiling "
    "tools/toolchain_hermetic.cc [for tool] failed: 2 input file(s) do not "
    "exist\n"
    "ERROR: /ws/tools/BUILD.bazel:1243:11: Compiling "
    "tools/toolchain_hermetic.cc failed: 2 input file(s) do not exist\n"
    "ERROR: /ws/tools/BUILD.bazel:1254:10: Compiling "
    "tools/toolchain_hermetic_filter.cc [for tool] failed: missing input file "
    "'//tools:toolchain_hermetic_filter.cc'\n"
    "ERROR: /ws/tools/BUILD.bazel:1254:10: Compiling "
    "tools/toolchain_hermetic_filter.cc [for tool] failed: missing input file "
    "'//tools:toolchain_hermetic.h'\n"
    "ERROR: /ws/tools/BUILD.bazel:1254:10: Compiling "
    "tools/toolchain_hermetic_filter.cc [for tool] failed: 2 input file(s) do "
    "not exist\n"
    "ERROR: /ws/tools/BUILD.bazel:1261:8: Compiling "
    "tools/toolchain_hermetic_test.cc failed: 1 input file(s) do not exist\n"
    "Use --verbose_failures to see the command lines of failed build steps.\n"
    "ERROR: Build did NOT complete successfully\n";

// The blocks of Main's stacked range under the harness question (2026-12-14;
// paths shortened): targets of OTHER packages fail analysis, each named by an
// "errors encountered resolving select() keys for <label>" line or by a
// "... error loading package 'p': ... and referenced by '<label>'" line.
constexpr char kRealSelectKeysRun[] =
    "ERROR: error loading package 'dcfs': cannot load '//dcfs:host_tools.bzl': "
    "no such file\n"
    "ERROR: /ws/tools/BUILD.bazel:124:13: error loading package 'test/qemu': "
    "cannot load '//test/qemu:host_tools.bzl': no such file and referenced by "
    "'//tools:modules_fuse_virtio_blk_cpio'\n"
    "ERROR: /ws/tools/sbom/BUILD.bazel:9:10: errors encountered resolving "
    "select() keys for //tools/sbom:sbom_test\n"
    "ERROR: Build did NOT complete successfully\n";

TEST(QuestionTest, TheMissingInputsOfARealCompileRunAreTheTrees) {
  ScriptedRunner runner = QuestionRunner();
  runner.test_results[kFirstSha] = Exit(1, kRealMissingInputsRun);
  absl::StatusOr<Report> checked = Check(runner, QuestionOptions(runner));
  ASSERT_TRUE(checked.ok()) << checked.status();
  Report report = *std::move(checked);
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_build, ElementsAre("//dcfs:foo_test"));
}

// A test of another package named by a select() keys line, or by an
// "error loading package ... and referenced by" line, is red by build: the
// package it depends on is the one that does not load.
TEST(QuestionTest, ASelectKeysOrReferencedByLineNamesTheFailingTarget) {
  for (std::string_view label :
       {"//tools/sbom:sbom_test", "//tools:modules_fuse_virtio_blk_cpio"}) {
    ScriptedRunner runner = QuestionRunner();
    runner.graph = {TestRule(std::string(label), {"//dcfs:foo_test.cc"})};
    runner.answers
        ["bazel query --output=build --noshow_progress "
         "kind(rule, //tools:*)"] = Exit(0, "");
    runner.answers
        ["bazel query --output=build --noshow_progress "
         "kind(rule, //tools/sbom:*)"] = Exit(0, "");
    runner.test_results[kFirstSha] = Exit(1, kRealSelectKeysRun);
    absl::StatusOr<Report> checked = Check(runner, QuestionOptions(runner));
    ASSERT_TRUE(checked.ok()) << checked.status();
    Report report = *std::move(checked);
    EXPECT_TRUE(report.Accepted()) << FormatReport(report);
    EXPECT_THAT(report.red_by_build, ElementsAre(label))
        << FormatReport(report);
  }
}

// A visibility error of the put-back (a target's visibility as main has it,
// against the tip's BUILD file) fails the analysis of the target that depends
// on it: the tree's, attributed to the target the ERROR line names ("in <kind>
// rule <label>:"). Bazel's own text, paths shortened; the message is on lines
// of its own, so only the "Visibility error" of the first line marks it.
constexpr char kVisibilityRun[] =
    "ERROR: /ws/tools/BUILD.bazel:2358:13: in sh_test rule "
    "//tools:weakens_test: Visibility error:\n"
    "target '//test/qemu:guest/io_budgets.txt' is not visible from\n"
    "target '//tools:weakens_test'\n"
    "Recommendation: modify the visibility declaration if you think the "
    "dependency is legitimate. For more info see "
    "https://bazel.build/concepts/visibility. To set the visibility of that "
    "source file target, use the exports_files() function\n"
    "ERROR: /ws/tools/BUILD.bazel:2358:13: Analysis of target "
    "'//tools:weakens_test' (config: 4da8f7e) failed\n"
    "WARNING: errors encountered while analyzing target "
    "'//tools:weakens_test', it will not be built.\n"
    "ERROR: command succeeded, but not all targets were analyzed\n"
    "ERROR: Build did NOT complete successfully\n";

TEST(QuestionTest, AVisibilityErrorOfThePutBackIsRedByBuildForItsTarget) {
  ScriptedRunner runner = QuestionRunner();
  runner.graph = {TestRule("//tools:weakens_test", {"//dcfs:foo_test.cc"})};
  runner.answers
      ["bazel query --output=build --noshow_progress "
       "kind(rule, //tools:*)"] = Exit(0, "");
  runner.test_results[kFirstSha] = Exit(1, kVisibilityRun);
  absl::StatusOr<Report> checked = Check(runner, QuestionOptions(runner));
  ASSERT_TRUE(checked.ok()) << checked.status();
  Report report = *std::move(checked);
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_build, ElementsAre("//tools:weakens_test"));
}

TEST(QuestionTest, ALoadFailureIsNotCountedForATestHoldingNoCase) {
  ScriptedRunner runner = EditedTestRunner("dcfs/foo_test.cc", "foo_test");
  ScriptEdit(runner, "dcfs/foo_test.cc", "@@ -1 +1 @@\n-// old\n+// new\n",
             "// new\nTEST(FooTest, Old) {\n}\n",
             "// old\nTEST(FooTest, Old) {\n}\n");
  runner.test_results[kFirstSha] = Exit(1, kRealLoadFailure);
  ASSERT_OK_AND_ASSIGN(
      Report report,
      Check(runner, EditedTestOptions(runner, "dcfs/foo_test.cc")));
  EXPECT_FALSE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_uncounted, ElementsAre("//dcfs:foo_test"));
}

// What a target that runs its cases and then checks their traces prints when
// the check fails: the gtest cases pass (test.xml), the target FAILED.
constexpr char kTraceCheckXml[] =
    "<testsuites><testsuite name=\"dcfs/foo_test\"><testcase "
    "name=\"dcfs/foo_test\" status=\"run\"></testcase><system-out>\n"
    "[ RUN      ] FooTest.New\n[       OK ] FooTest.New (0 ms)\n"
    "INVALID: ident/FooTest.New@2: the model explains 3 of 5 events\n"
    "</system-out></testsuite></testsuites>\n";

ScriptedRunner TraceCheckRunner(ScriptedRunner runner) {
  constexpr char kXml[] = "/out/k8-fastbuild/testlogs/dcfs/foo_test/test.xml";
  runner.answers["bazel info bazel-testlogs"] =
      Exit(0, "/out/k8-fastbuild/testlogs\n");
  runner.files[kXml] = "stale";
  runner.written_by_test[kXml] = kTraceCheckXml;
  runner.test_results[kFirstSha] = Exit(
      kBazelTestsFailed,
      absl::StrCat("//dcfs:foo_test                FAILED in 1s\n"
                   "==================== Test output for //dcfs:foo_test:\n"
                   "[ RUN      ] FooTest.New\n"
                   "[       OK ] FooTest.New (0 ms)\n"
                   "INVALID: ident/FooTest.New@2: the model explains 3 of "
                   "5 events\n",
                   std::string(kBazelRule, '='), "\n"));
  return runner;
}

// A target whose verdict comes from a step after its cases is red by case, not
// "only in cases the range does not change", when it holds a case of the range.
TEST(QuestionTest, ATargetThatFailedOutsideItsCasesIsRedByCase) {
  ScriptedRunner runner = TraceCheckRunner(QuestionRunner());
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, QuestionOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_outside_cases, ElementsAre("//dcfs:foo_test"));
  EXPECT_THAT(report.red_in_unchanged_cases, IsEmpty());
  EXPECT_THAT(FormatReport(report),
              HasSubstr("red by case (the target failed outside its cases): "
                        "//dcfs:foo_test: INVALID: ident/FooTest.New@2: the "
                        "model explains 3 of 5 events"));
}

TEST(QuestionTest, ATargetThatFailedOutsideItsCasesHoldingNoCaseIsNotCounted) {
  ScriptedRunner runner =
      TraceCheckRunner(EditedTestRunner("dcfs/foo_test.cc", "foo_test"));
  ScriptEdit(runner, "dcfs/foo_test.cc", "@@ -1 +1 @@\n-// old\n+// new\n",
             "// new\nTEST(FooTest, Old) {\n}\n",
             "// old\nTEST(FooTest, Old) {\n}\n");
  ASSERT_OK_AND_ASSIGN(
      Report report,
      Check(runner, EditedTestOptions(runner, "dcfs/foo_test.cc")));
  EXPECT_FALSE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_uncounted, ElementsAre("//dcfs:foo_test"));
  EXPECT_THAT(report.red_outside_cases, IsEmpty());
}

// A failure that names no case (the log was not printed, or the test is a shell
// script with no cases) cannot be said to be in cases the range does not
// change: it is red by case.
TEST(QuestionTest, AFailureNamingNoCaseIsRedByCase) {
  ScriptedRunner runner = QuestionRunner();
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:foo_test                FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, QuestionOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_case, ElementsAre("//dcfs:foo_test"));
  EXPECT_THAT(report.red_in_unchanged_cases, IsEmpty());
}

// ... but only if the target holds a change of the range: a nameless failure of
// a test the range does not touch is not the range's red.
TEST(QuestionTest, AFailureNamingNoCaseOfATestHoldingNoChangeIsNotCounted) {
  ScriptedRunner runner = QuestionRunner();
  // dcfs/foo_test.cc: only a comment above the cases changes.
  runner.answers[DiffTree()] =
      Exit(0, "M\tdcfs/foo_test.cc\nM\tdcfs/BUILD.bazel\n");
  ScriptEdit(runner, "dcfs/foo_test.cc", "@@ -1 +1 @@\n-// old\n+// new\n",
             "// new\nTEST(FooTest, Old) {\n}\n",
             "// old\nTEST(FooTest, Old) {\n}\n");
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:foo_test                FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, QuestionOptions(runner)));
  EXPECT_FALSE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_uncounted, ElementsAre("//dcfs:foo_test"));
  EXPECT_THAT(report.red_by_case, IsEmpty());
}

TEST(QuestionTest, AFailingShellTestHoldingAChangeIsRedByCase) {
  ScriptedRunner runner = EditedTestRunner("dcfs/x_test.sh", "x_test");
  ScriptEdit(runner, "dcfs/x_test.sh", "@@ -3 +3 @@\n-echo hi\n+echo ho\n",
             "# first\n# old\necho ho\n", "# first\n# old\necho hi\n");
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:x_test                  FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(
      Report report,
      Check(runner, EditedTestOptions(runner, "dcfs/x_test.sh")));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_case, ElementsAre("//dcfs:x_test"));
  EXPECT_THAT(report.red_in_unchanged_cases, IsEmpty());
}

// The cases a failed target's own test.xml names decide which cases failed when
// the run's output names none: a changed one is red by case, an unchanged one
// is said so.
ScriptedRunner FailedCaseXmlRunner(std::string_view failed_case) {
  constexpr char kXml[] = "/out/k8-fastbuild/testlogs/dcfs/foo_test/test.xml";
  ScriptedRunner runner = QuestionRunner();
  ScriptFooTestCases(runner, "@@ -5,0 +6,3 @@\n+TEST(FooTest, New) {\n+}\n",
                     "TEST(FooTest, Old) {\n}\n\nTEST(FooTest, Mid) {\n}\n\n"
                     "TEST(FooTest, New) {\n}\n");
  runner.answers["bazel info bazel-testlogs"] =
      Exit(0, "/out/k8-fastbuild/testlogs\n");
  runner.files[kXml] = "stale";
  runner.written_by_test[kXml] = absl::StrCat(
      "<testsuites><testsuite name=\"dcfs/foo_test\"><testcase "
      "name=\"dcfs/foo_test\" status=\"run\"></testcase><system-out>\n"
      "[ RUN      ] ",
      failed_case, "\n[  FAILED  ] ", failed_case,
      " (0 ms)\n</system-out></testsuite></testsuites>\n");
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:foo_test                FAILED in 1s\n");
  return runner;
}

TEST(QuestionTest, TheFailedCasesOfATestXmlDecideChangedOrNot) {
  ScriptedRunner changed = FailedCaseXmlRunner("FooTest.New");
  ASSERT_OK_AND_ASSIGN(Report red, Check(changed, QuestionOptions(changed)));
  EXPECT_THAT(red.red_by_case, ElementsAre("//dcfs:foo_test"))
      << FormatReport(red);
  ScriptedRunner unchanged = FailedCaseXmlRunner("FooTest.Old");
  ASSERT_OK_AND_ASSIGN(Report weak,
                       Check(unchanged, QuestionOptions(unchanged)));
  EXPECT_THAT(weak.red_in_unchanged_cases, ElementsAre("//dcfs:foo_test"))
      << FormatReport(weak);
}

// In a question a changed case that failed in no target is no refusal of the
// question: it is reported, for the history gate to judge across questions.
TEST(QuestionTest, ACaseThatDidNotFailIsReportedNotRefused) {
  // foo_test fails only in FooTest.Old; foo_b_test (a variant) passes having
  // run only the old case: the new case failed nowhere.
  ScriptedRunner runner =
      CaseVariantRunner(kNewCaseHunk, Failed("FooTest.Old"), "FooTest.Old");
  runner.answers[kQueryDcfs] = Exit(0, "");
  Options options = OptionsOf(runner);
  options.question_mode = true;
  options.required_files = {"dcfs/foo_test.cc", "dcfs/BUILD.bazel"};
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
  EXPECT_THAT(report.reasons,
              Not(Contains(HasSubstr("did not fail at the first commit"))))
      << FormatReport(report);
  EXPECT_THAT(report.cases_not_failed, Contains("FooTest.New"));
  EXPECT_THAT(FormatReport(report),
              HasSubstr("case did not fail: FooTest.New"));
}

// A changed case whose target failed with no case named (a wrapped guest test,
// no log) is red in the question: it is not reported as one that did not fail.
TEST(QuestionTest, ACaseOfATargetThatFailedNamelessIsRedInTheQuestion) {
  ScriptedRunner runner = CaseVariantRunner(kNewCaseHunk, "", "FooTest.Old");
  runner.answers[kQueryDcfs] = Exit(0, "");
  Options options = OptionsOf(runner);
  options.question_mode = true;
  options.required_files = {"dcfs/foo_test.cc", "dcfs/BUILD.bazel"};
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
  EXPECT_THAT(report.cases_red, Contains("FooTest.New"))
      << FormatReport(report);
  EXPECT_THAT(report.cases_not_failed, IsEmpty()) << FormatReport(report);
}

// Cases that failed nowhere are reported only when a target passed without
// running any changed case (it selects other cases): else the question is
// judged by its targets alone.
TEST(QuestionTest, NoCaseIsReportedNotFailedWhenNoTargetSelectsOtherCases) {
  ScriptedRunner runner =
      CaseVariantRunner(kNewCaseHunk, Failed("FooTest.Old"), "FooTest.New");
  runner.answers[kQueryDcfs] = Exit(0, "");
  Options options = OptionsOf(runner);
  options.question_mode = true;
  options.required_files = {"dcfs/foo_test.cc", "dcfs/BUILD.bazel"};
  absl::StatusOr<Report> report = Check(runner, options);
  ASSERT_TRUE(report.ok()) << report.status();
  EXPECT_THAT(report->cases_not_failed, IsEmpty()) << FormatReport(*report);
}

// A test that prints Bazel's summary lines as fixtures (as the tool's own CLI
// test does) fakes nothing: its log is read for its own failed cases only,
// never for another target's verdict or for the cases of another target's log.
TEST(QuestionTest, TheLogOfATestIsNotReadAsBazelsSummary) {
  ScriptedRunner runner = CaseVariantRunner(kNewCaseHunk, "", "FooTest.Old");
  runner.answers[kQueryDcfs] = Exit(0, "");
  runner.test_results[kFirstSha] = Exit(
      kBazelTestsFailed,
      absl::StrCat("//dcfs:foo_test                FAILED in 1s\n",
                   "//dcfs:foo_b_test              PASSED in 1s\n",
                   "==================== Test output for //dcfs:foo_test:\n",
                   "//dcfs:foo_b_test FAILED in 1s\n",
                   "[  FAILED  ] Other.Fixture (0 ms)\n",
                   "[  FAILED  ] FooTest.New (0 ms)\n",
                   std::string(kBazelRule, '='), "\n"));
  Options options = OptionsOf(runner);
  options.question_mode = true;
  options.required_files = {"dcfs/foo_test.cc", "dcfs/BUILD.bazel"};
  absl::StatusOr<Report> report = Check(runner, options);
  ASSERT_TRUE(report.ok()) << report.status();
  EXPECT_THAT(report->at_first.failed, ElementsAre("//dcfs:foo_test"));
  EXPECT_THAT(report->at_first.passed, Contains("//dcfs:foo_b_test"));
  EXPECT_THAT(report->at_first.failing, Not(Contains("//dcfs:foo_b_test")));
  // The cases of its own log are its failed cases.
  EXPECT_THAT(report->at_first.failing, Contains("FooTest.New"));
}

// A log may print a line of 80 equal signs itself (this tool's tests print
// Bazel-shaped fixtures, footers included, in their failure messages): only one
// followed by a line of Bazel's own closes it.
TEST(QuestionTest, ALogThatPrintsAFooterOfItsOwnIsReadToItsRealEnd) {
  ScriptedRunner runner = CaseVariantRunner(kNewCaseHunk, "", "FooTest.Old");
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           absl::StrCat(
               "==================== Test output for //dcfs:foo_test:\n",
               std::string(kBazelRule, '='), "\n",
               "//dcfs:foo_b_test FAILED in 1s\n",
               "[  FAILED  ] Late.Case (0 ms)\n", std::string(kBazelRule, '='),
               "\n", "INFO: Build completed, 1 test FAILED\n",
               "//dcfs:foo_test                FAILED in 1s\n",
               "//dcfs:foo_b_test              PASSED in 1s\n"));
  absl::StatusOr<Report> report = Check(runner, OptionsOf(runner));
  ASSERT_TRUE(report.ok()) << report.status();
  EXPECT_THAT(report->at_first.failed, ElementsAre("//dcfs:foo_test"));
  EXPECT_THAT(report->at_first.failing, Contains("Late.Case"));
  EXPECT_THAT(report->at_first.passed, Contains("//dcfs:foo_b_test"));
}

// The cases of the run are not the cases of every target of it: one failing
// target names a case the range does not change (here a gtest), another names
// none (a shell test holding a change): that one is red by case, counted.
TEST(QuestionTest, ACaseOfAnotherTargetsFailureIsNotAttributedToAShellTest) {
  ScriptedRunner runner = CaseVariantRunner(kNewCaseHunk, "", "FooTest.Old");
  runner.answers[kQueryDcfs] = Exit(0, "");
  // The shell test leaves no test.xml of cases.
  runner.written_by_test.erase(kVariantXml);
  runner.files.erase(kVariantXml);
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           absl::StrCat(LogOf("//dcfs:foo_test", Failed("FooTest.Old")),
                        "//dcfs:foo_test                FAILED in 1s\n"
                        "//dcfs:foo_b_test              FAILED in 1s\n"));
  Options options = OptionsOf(runner);
  options.question_mode = true;
  options.required_files = {"dcfs/foo_test.cc", "dcfs/BUILD.bazel"};
  absl::StatusOr<Report> report = Check(runner, options);
  ASSERT_TRUE(report.ok()) << report.status();
  EXPECT_THAT(report->red_in_unchanged_cases, ElementsAre("//dcfs:foo_test"))
      << FormatReport(*report);
  EXPECT_THAT(report->red_by_case, ElementsAre("//dcfs:foo_b_test"))
      << FormatReport(*report);
}

// The likeliest forger is this tool's own tests: a failing EXPECT message
// prints a whole Bazel tail as a fixture, footer and summary lines included,
// before the log's real footer. Only the last footer before the next log or the
// end closes the block (a known limit until F1534, the Build Event Protocol,
// replaces the text parse: a log whose tail is not followed by a footer of its
// own is not told apart).
TEST(QuestionTest, ALogThatPrintsABazelTailIsReadToItsRealEnd) {
  ScriptedRunner runner = CaseVariantRunner(kNewCaseHunk, "", "FooTest.Old");
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           absl::StrCat(
               "==================== Test output for //dcfs:foo_test:\n",
               std::string(kBazelRule, '='), "\n",
               "INFO: Build completed successfully, 2 total actions\n",
               "//dcfs:foo_b_test              FAILED in 1s\n",
               "[  FAILED  ] Late.Case (0 ms)\n", std::string(kBazelRule, '='),
               "\n", "INFO: Build completed, 1 test FAILED, 2 total actions\n",
               "//dcfs:foo_test                FAILED in 1s\n",
               "//dcfs:foo_b_test              PASSED in 1s\n"));
  absl::StatusOr<Report> report = Check(runner, OptionsOf(runner));
  ASSERT_TRUE(report.ok()) << report.status();
  EXPECT_THAT(report->at_first.failed, ElementsAre("//dcfs:foo_test"));
  EXPECT_THAT(report->at_first.passed, Contains("//dcfs:foo_b_test"));
  EXPECT_THAT(report->at_first.failing, Contains("Late.Case"));
}

// Between two failing logs Bazel prints the verdict line of the next ("FAIL:
// //pkg:b (Exit 1) (see ...)"): the first log ends at its footer, and takes
// none of the next one's cases. A shell test holding the change fails with no
// case named; a gtest then fails in a case the range does not change.
TEST(QuestionTest, TwoFailingLogsInARowAreReadEachToItsOwnEnd) {
  ScriptedRunner runner = CaseVariantRunner(kNewCaseHunk, "", "FooTest.Old");
  runner.answers[kQueryDcfs] = Exit(0, "");
  runner.written_by_test.erase(kVariantXml);
  runner.files.erase(kVariantXml);
  std::string rule(kBazelRule, '=');
  runner.test_results[kFirstSha] = Exit(
      kBazelTestsFailed,
      absl::StrCat(
          "FAIL: //dcfs:foo_test (Exit 1) (see /ws/foo_test/test.log)\n",
          "==================== Test output for //dcfs:foo_test:\n",
          "the shell script failed\n", rule, "\n",
          "FAIL: //dcfs:foo_b_test (Exit 1) (see /ws/foo_b_test/test.log)\n",
          "==================== Test output for //dcfs:foo_b_test:\n",
          Failed("FooTest.Old"), "\n", rule, "\n",
          "INFO: Build completed, 2 tests FAILED, 3 total actions\n",
          "//dcfs:foo_test                FAILED in 1s\n",
          "//dcfs:foo_b_test              FAILED in 1s\n"));
  Options options = OptionsOf(runner);
  options.question_mode = true;
  options.required_files = {"dcfs/foo_test.cc", "dcfs/BUILD.bazel"};
  absl::StatusOr<Report> report = Check(runner, options);
  ASSERT_TRUE(report.ok()) << report.status();
  EXPECT_THAT(report->red_by_case, ElementsAre("//dcfs:foo_test"))
      << FormatReport(*report);
  EXPECT_THAT(report->red_in_unchanged_cases, ElementsAre("//dcfs:foo_b_test"))
      << FormatReport(*report);
}

// A sharded test prints a log per shard ("Test output for //t (shard 1 of 2):")
// and the cases of each are its failures (here one the range does not change).
TEST(QuestionTest, TheLogsOfAShardedTestAreItsOwn) {
  ScriptedRunner runner = CaseVariantRunner(kNewCaseHunk, "", "FooTest.Old");
  runner.answers[kQueryDcfs] = Exit(0, "");
  runner.written_by_test.erase(kVariantXml);
  runner.files.erase(kVariantXml);
  std::string rule(kBazelRule, '=');
  runner.test_results[kFirstSha] = Exit(
      kBazelTestsFailed,
      absl::StrCat("==================== Test output for //dcfs:foo_test "
                   "(shard 2 of 2):\n",
                   Failed("FooTest.Old"), "\n", rule, "\n",
                   "INFO: Build completed, 1 test FAILED, 2 total actions\n",
                   "//dcfs:foo_test                FAILED in 1s\n"));
  Options options = OptionsOf(runner);
  options.question_mode = true;
  options.required_files = {"dcfs/foo_test.cc", "dcfs/BUILD.bazel"};
  absl::StatusOr<Report> report = Check(runner, options);
  ASSERT_TRUE(report.ok()) << report.status();
  EXPECT_THAT(report->red_in_unchanged_cases, Contains("//dcfs:foo_test"))
      << FormatReport(*report);
}

// Labels that share a prefix (//dcfs:foo_test and //dcfs:foo_test_b) each read
// only their own log.
TEST(QuestionTest, TargetsWhoseLabelsShareAPrefixEachReadTheirOwnLog) {
  ScriptedRunner runner = CaseVariantRunner(kNewCaseHunk, "", "FooTest.Old");
  runner.answers[kQueryDcfs] = Exit(0, "");
  runner.graph = {TestRule("//dcfs:foo_test", {"//dcfs:foo_test.cc"}),
                  TestRule("//dcfs:foo_test_b", {"//dcfs:foo_test.cc"})};
  runner.written_by_test.erase(kVariantXml);
  runner.files.erase(kVariantXml);
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           absl::StrCat(LogOf("//dcfs:foo_test_b", Failed("FooTest.New")),
                        LogOf("//dcfs:foo_test", Failed("FooTest.Old")),
                        "//dcfs:foo_test                FAILED in 1s\n"
                        "//dcfs:foo_test_b              FAILED in 1s\n"));
  Options options = OptionsOf(runner);
  options.question_mode = true;
  options.required_files = {"dcfs/foo_test.cc", "dcfs/BUILD.bazel"};
  absl::StatusOr<Report> report = Check(runner, options);
  ASSERT_TRUE(report.ok()) << report.status();
  EXPECT_THAT(report->red_by_case, ElementsAre("//dcfs:foo_test_b"))
      << FormatReport(*report);
  EXPECT_THAT(report->red_in_unchanged_cases, ElementsAre("//dcfs:foo_test"))
      << FormatReport(*report);
}

// A sharded target prints a log per shard: the changed case may fail in the
// second, so reading only the first block would miss it.
TEST(QuestionTest, EveryShardBlockOfAShardedTargetIsRead) {
  ScriptedRunner runner = CaseVariantRunner(kNewCaseHunk, "", "FooTest.Old");
  runner.answers[kQueryDcfs] = Exit(0, "");
  runner.written_by_test.erase(kVariantXml);
  runner.files.erase(kVariantXml);
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           absl::StrCat(
               LogOf("//dcfs:foo_test (shard 1 of 2)", Failed("FooTest.Old")),
               LogOf("//dcfs:foo_test (shard 2 of 2)", Failed("FooTest.New")),
               "//dcfs:foo_test                FAILED in 1s\n"));
  Options options = OptionsOf(runner);
  options.question_mode = true;
  options.required_files = {"dcfs/foo_test.cc", "dcfs/BUILD.bazel"};
  absl::StatusOr<Report> report = Check(runner, options);
  ASSERT_TRUE(report.ok()) << report.status();
  EXPECT_THAT(report->red_by_case, Contains("//dcfs:foo_test"))
      << FormatReport(*report);
  EXPECT_THAT(report->red_in_unchanged_cases, IsEmpty())
      << FormatReport(*report);
}

// ... and the log of another failed target gives no case to this one.
TEST(QuestionTest, ACaseOfAnotherTargetsLogIsNotThisTargetsFailure) {
  ScriptedRunner runner = CaseVariantRunner(kNewCaseHunk, "", "FooTest.Old");
  runner.test_results[kFirstSha] = Exit(
      kBazelTestsFailed,
      absl::StrCat("//dcfs:foo_test                FAILED in 1s\n",
                   "//dcfs:foo_b_test              FAILED in 1s\n",
                   "==================== Test output for //dcfs:foo_b_test:\n",
                   "[  FAILED  ] Unrelated.Case (0 ms)\n",
                   std::string(kBazelRule, '='), "\n"));
  absl::StatusOr<Report> report = Check(runner, OptionsOf(runner));
  ASSERT_TRUE(report.ok()) << report.status();
  // foo_test printed no log: only foo_b_test's own case names are failing.
  EXPECT_THAT(report->at_first.failing, Contains("Unrelated.Case"));
  EXPECT_THAT(report->at_first.failing, Not(Contains("FooTest.New")));
}

// A question over foo_test.cc (A) with a variant that runs only the old case, a
// trace test that RUNS foo_test.cc through its data without listing it, and the
// runs `results` give.
ScriptedRunner TraceOwnerRunner(std::string_view results) {
  ScriptedRunner r = CaseVariantRunner(kNewCaseHunk, "", "FooTest.Old");
  r.graph.push_back(
      TestRule("//dcfs:foo_trace_test", {}, {"//dcfs:foo_test.cc"}));
  r.answers[kQueryDcfs] = Exit(0, "");
  r.test_results[kFirstSha] = Exit(kBazelTestsFailed, std::string(results));
  return r;
}

Options TraceOwnerOptions(const ScriptedRunner &runner) {
  Options options = OptionsOf(runner);
  options.question_mode = true;
  options.required_files = {"dcfs/foo_test.cc", "dcfs/BUILD.bazel"};
  return options;
}

constexpr char kTraceOwnerResults[] =
    "//dcfs:foo_test                PASSED in 1s\n"
    "//dcfs:foo_b_test              PASSED in 1s\n"
    "//dcfs:foo_trace_test          FAILED in 1s\n";

// A test that runs the changed test source through its inputs (the trace test
// over an initramfs embedding the binary) is judged too, and its failure as a
// whole satisfies the case it holds: the case is red in the question.
TEST(QuestionTest, ATestThatRunsAChangedSourceThroughItsInputsIsJudged) {
  ScriptedRunner runner = TraceOwnerRunner(kTraceOwnerResults);
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, TraceOwnerOptions(runner)));
  EXPECT_THAT(report.ran, Contains("//dcfs:foo_trace_test"))
      << FormatReport(report);
  EXPECT_THAT(report.cases_red, Contains("FooTest.New"))
      << FormatReport(report);
  EXPECT_THAT(report.cases_not_failed, IsEmpty()) << FormatReport(report);
}

// ... and so does its failure as a whole when its test.xml shows the case RAN
// there, whatever the result: a crash in the case leaves no failure line.
TEST(QuestionTest, AWholeFailureSatisfiesACaseItsTestXmlShowsRan) {
  ScriptedRunner runner = TraceOwnerRunner(kTraceOwnerResults);
  constexpr char kXml[] =
      "/out/k8-fastbuild/testlogs/dcfs/foo_trace_test/test.xml";
  runner.files[kXml] = "stale";
  runner.written_by_test[kXml] =
      CaseXml("FooTest.New\n[       OK ] FooTest.New");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, TraceOwnerOptions(runner)));
  EXPECT_THAT(report.cases_red, Contains("FooTest.New"))
      << FormatReport(report);
  EXPECT_THAT(report.cases_not_failed, IsEmpty()) << FormatReport(report);
}

// An own target filtered to one case (gtest_filter=FooTest.Old) that fails
// outside its cases ran nothing of the range: it is not the question's red.
TEST(QuestionTest, AFilteredOwnTargetThatNeverRanTheChangedCaseIsNotCounted) {
  ScriptedRunner runner = CaseVariantRunner(kNewCaseHunk, "", "FooTest.Old");
  runner.answers[kQueryDcfs] = Exit(0, "");
  runner.graph = {TestRule("//dcfs:foo_test", {"//dcfs:foo_test.cc"})};
  runner.answers[DiffTree()] =
      Exit(0, "M\tdcfs/foo_test.cc\nM\tdcfs/BUILD.bazel\n");
  runner.written_by_test.erase(kVariantXml);
  runner.files.erase(kVariantXml);
  constexpr char kXml[] = "/out/k8-fastbuild/testlogs/dcfs/foo_test/test.xml";
  runner.files[kXml] = "stale";
  runner.written_by_test[kXml] = CaseXml("FooTest.Old");
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:foo_test                FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, TraceOwnerOptions(runner)));
  EXPECT_FALSE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_outside_cases, IsEmpty()) << FormatReport(report);
}

// A crash in the changed case: Bazel's generated test.xml has the "[ RUN ]"
// line in its system-out and a failure, but no "[  FAILED  ]" line: the case
// ran, so the failure is red by case.
TEST(QuestionTest, ACrashInTheChangedCaseIsRed) {
  ScriptedRunner runner = CaseVariantRunner(kNewCaseHunk, "", "FooTest.Old");
  runner.answers[kQueryDcfs] = Exit(0, "");
  runner.graph = {TestRule("//dcfs:foo_test", {"//dcfs:foo_test.cc"})};
  runner.answers[DiffTree()] =
      Exit(0, "M\tdcfs/foo_test.cc\nM\tdcfs/BUILD.bazel\n");
  runner.written_by_test.erase(kVariantXml);
  runner.files.erase(kVariantXml);
  constexpr char kXml[] = "/out/k8-fastbuild/testlogs/dcfs/foo_test/test.xml";
  runner.files[kXml] = "stale";
  runner.written_by_test[kXml] =
      "<testsuites><testsuite name=\"dcfs/foo_test\"><testcase "
      "name=\"dcfs/foo_test\" status=\"run\"><failure message=\"crash\"/>"
      "</testcase><system-out>\n[ RUN      ] FooTest.New\n</system-out>"
      "</testsuite></testsuites>\n";
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed, "//dcfs:foo_test                FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, TraceOwnerOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.cases_red, Contains("FooTest.New"))
      << FormatReport(report);
}

// A changed .cc that is no test source (a helper under testdata) makes no
// target own: the target that only reads it through its data is no judge of
// the range's cases.
TEST(QuestionTest, AChangedNonTestSourceMakesNoTargetOwn) {
  ScriptedRunner runner = TraceOwnerRunner(kTraceOwnerResults);
  runner.graph.push_back(
      TestRule("//dcfs:helper_user_test", {}, {"//dcfs:testdata/helper.cc"}));
  runner.answers[DiffTree()] = Exit(0,
                                    "A\tdcfs/foo_test.cc\n"
                                    "M\tdcfs/testdata/helper.cc\n"
                                    "M\tdcfs/BUILD.bazel\n");
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           absl::StrCat(kTraceOwnerResults,
                        "//dcfs:helper_user_test        PASSED in 1s\n"));
  Options options = TraceOwnerOptions(runner);
  options.required_files = {"dcfs/foo_test.cc", "dcfs/testdata/helper.cc",
                            "dcfs/BUILD.bazel"};
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
  EXPECT_THAT(report.ran, Not(Contains("//dcfs:helper_user_test")))
      << FormatReport(report);
}

// A filtered target (gtest_filter to one case) that fails as a whole has run
// only the cases its test.xml lists: a changed case it does not list never ran
// there, and the failure does not make it red.
TEST(QuestionTest, AWholeFailureOfAFilteredTargetSatisfiesNoCaseItNeverRan) {
  ScriptedRunner runner = TraceOwnerRunner(kTraceOwnerResults);
  constexpr char kXml[] =
      "/out/k8-fastbuild/testlogs/dcfs/foo_trace_test/test.xml";
  runner.files[kXml] = "stale";
  runner.written_by_test[kXml] = CaseXml("FooTest.Old");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, TraceOwnerOptions(runner)));
  EXPECT_THAT(report.cases_red, Not(Contains("FooTest.New")))
      << FormatReport(report);
  EXPECT_THAT(report.cases_not_failed, Contains("FooTest.New"))
      << FormatReport(report);
}

// A script every guest test shares (lib.sh in the initramfs) is no test's own
// source: a range that changes it does not make every guest test own and
// required, each passing one refused.
TEST(QuestionTest, ASharedGuestScriptDoesNotMakeEveryGuestTestOwn) {
  ScriptedRunner runner = TraceOwnerRunner(
      "//dcfs:foo_test                PASSED in 1s\n"
      "//dcfs:foo_b_test              PASSED in 1s\n"
      "//dcfs:foo_trace_test          FAILED in 1s\n"
      "//dcfs:guest_test              PASSED in 1s\n");
  runner.graph.push_back(TestRule("//dcfs:guest_test", {}, {"//dcfs:lib.sh"}));
  runner.answers[DiffTree()] = Exit(0,
                                    "A\tdcfs/foo_test.cc\n"
                                    "M\tdcfs/lib.sh\n"
                                    "M\tdcfs/BUILD.bazel\n");
  Options options = TraceOwnerOptions(runner);
  options.required_files = {"dcfs/foo_test.cc", "dcfs/lib.sh",
                            "dcfs/BUILD.bazel"};
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
  EXPECT_THAT(report.passed_with_cases, Not(Contains("//dcfs:guest_test")))
      << FormatReport(report);
  EXPECT_THAT(report.ran, Not(Contains("//dcfs:guest_test")))
      << FormatReport(report);
}

TEST(QuestionTest, ARealCompilerErrorOfTheTreeIsRed) {
  ScriptedRunner runner = QuestionRunner();
  runner.test_results[kFirstSha] = Exit(
      1, absl::StrCat(kClangError, "//dcfs:foo_test        FAILED TO BUILD\n"));
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, QuestionOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_build, ElementsAre("//dcfs:foo_test"));
}

TEST(QuestionTest, ALinkerErrorAndAMissingInputAreRed) {
  for (std::string_view text :
       {"ERROR: /ws/dcfs/BUILD.bazel:5:8: Linking dcfs/foo_test failed: "
        "(Exit 1): clang failed\n"
        "ld.lld: error: undefined symbol: Foo\n",
        "ERROR: /ws/dcfs/BUILD.bazel:5:8: Compiling dcfs/foo_test.cc failed: "
        "missing input file '//dcfs:new.cc'\n"}) {
    ScriptedRunner runner = QuestionRunner();
    runner.test_results[kFirstSha] =
        Exit(1, absl::StrCat(text, "//dcfs:foo_test        FAILED TO BUILD\n"));
    ASSERT_OK_AND_ASSIGN(Report report, Check(runner, QuestionOptions(runner)));
    EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  }
}

// An existing test whose analysis fails with the real text of a missing
// repository (MODULE.bazel put back), the error naming only a library: red
// through a dependency, not counted. An added test counts.
TEST(QuestionTest, AnAnalysisFailureNamingOnlyADependencyIsNotCountedForATest) {
  ScriptedRunner runner = EditedTestRunner("dcfs/foo_test.cc", "foo_test");
  ScriptEdit(runner, "dcfs/foo_test.cc",
             "@@ -2 +2 @@\n-  Call(1);\n+  Call(2);\n",
             "TEST(FooTest, Old) {\n  Call(2);\n}\n");
  runner.test_results[kFirstSha] = Exit(1, kRealAnalysisError);
  ASSERT_OK_AND_ASSIGN(
      Report report,
      Check(runner, EditedTestOptions(runner, "dcfs/foo_test.cc")));
  EXPECT_FALSE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_uncounted, ElementsAre("//dcfs:foo_test"));
  EXPECT_THAT(report.reasons, Not(Contains(HasSubstr("did not finish"))));
}

// A target that cannot build and holds no case of the range (U adds a source to
// a library, untested, and a comment to foo_test.cc) is red by build but not
// counted: it does not satisfy the question, which is refused as it was on
// main.
TEST(QuestionTest, ATargetThatCannotBuildButHoldsNoCaseOfTheRangeIsNotCounted) {
  ScriptedRunner runner = QuestionRunner();
  ScriptFooTestCases(runner, "@@ -1 +1 @@\n-// old\n+// new\n",
                     "// new\nTEST(FooTest, Old) {\n}\n");
  runner.test_results[kFirstSha] =
      Exit(1,
           "ERROR: /ws/dcfs/BUILD.bazel:3:1: no such target "
           "'//dcfs:new_feature.cc'\n"
           "//dcfs:foo_test                FAILED TO BUILD\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, QuestionOptions(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.red_uncounted, ElementsAre("//dcfs:foo_test"));
  EXPECT_THAT(report.red_by_build, IsEmpty());
  EXPECT_THAT(FormatReport(report),
              HasSubstr("red by build, but it holds no case of the range: not "
                        "counted: //dcfs:foo_test"));
}

// U changes a signature and updates a call inside a test case: the target holds
// a changed case, and is counted (as on main).
TEST(QuestionTest, ATargetThatCannotBuildAndHoldsAChangedCaseIsCounted) {
  ScriptedRunner runner = QuestionRunner();
  ScriptFooTestCases(runner, "@@ -2 +2 @@\n-  Call(1);\n+  Call(1, true);\n",
                     "TEST(FooTest, Old) {\n  Call(1, true);\n}\n");
  runner.test_results[kFirstSha] = Exit(
      1,
      "ERROR: /ws/dcfs/foo_test.cc:2:3: Compiling dcfs/foo_test.cc failed: "
      "(Exit 1): clang failed\n"
      "dcfs/foo_test.cc:2:3: error: no matching function for call to 'Call'\n"
      "//dcfs:foo_test                FAILED TO BUILD\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, QuestionOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_build, ElementsAre("//dcfs:foo_test"));
  EXPECT_THAT(report.red_uncounted, IsEmpty());
}

// A failure of a case the range does not change is said so, though every target
// failed (nothing passed to make the changed cases known).
TEST(QuestionTest, AFailureOfOnlyUnchangedCasesIsSaidSoWhenEveryTargetFails) {
  ScriptedRunner runner = QuestionRunner();
  ScriptFooTestCases(
      runner, "@@ -3,0 +4,4 @@\n+\n+TEST(FooTest, New) {\n+  Call();\n+}\n",
      "TEST(FooTest, Old) {\n  Call();\n}\n\nTEST(FooTest, New) {\n  "
      "Call();\n}\n");
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           absl::StrCat(LogOf("//dcfs:foo_test", Failed("FooTest.Old")),
                        "//dcfs:foo_test                FAILED in 1s\n"));
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, QuestionOptions(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_in_unchanged_cases, ElementsAre("//dcfs:foo_test"));
  EXPECT_THAT(report.red_by_case, IsEmpty());
}

// A target that passed having run a case the range adds is not refused by the
// question: the history gate decides with the other questions' verdicts.
TEST(QuestionTest, ATargetThatPassedHavingRunACaseIsListedNotRefused) {
  ScriptedRunner runner = QuestionRunner();
  runner.graph.push_back(TestRule("//dcfs:foo_b_test", {"//dcfs:foo_test.cc"}));
  ScriptFooTestCases(
      runner, "@@ -3,0 +4,4 @@\n+\n+TEST(FooTest, New) {\n+  Call();\n+}\n",
      "TEST(FooTest, Old) {\n  Call();\n}\n\nTEST(FooTest, New) {\n  "
      "Call();\n}\n");
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_test                FAILED in 1s\n"
           "[  FAILED  ] FooTest.New (0 ms)\n"
           "//dcfs:foo_b_test              PASSED in 1s\n");
  runner.test_results[kLastSha] =
      Exit(0, "//dcfs:foo_test PASSED in 1s\n//dcfs:foo_b_test PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, QuestionOptions(runner)));
  EXPECT_THAT(report.red_by_case, ElementsAre("//dcfs:foo_test"));
  EXPECT_THAT(report.reasons, Not(Contains(HasSubstr("foo_b_test"))));
}

// P (foo.cc and a case of foo_test.cc) and H (a .bzl and its *_test.bzl): the
// harness question has foo_test.cc only as the files another commit changes, so
// foo_test runs lenient and is not listed, though the Starlark file is first
// among the required ones.
TEST(QuestionTest, AStarlarkFileDoesNotTakeTheLenientTargetsBack) {
  ScriptedRunner runner = StarlarkBesideTestsRunner();
  runner.answers[DiffTree()] = Exit(0,
                                    "A\tdcfs/foo_test.bzl\n"
                                    "A\tdcfs/foo_test.cc\n"
                                    "M\tdcfs/BUILD.bazel\n");
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_analysis_test       FAILED in 1s\n"
           "//dcfs:foo_test                PASSED in 1s\n"
           "//dcfs:foo_b_test              PASSED in 1s\n");
  Options options = OptionsOf(runner);
  options.question_mode = true;
  options.required_files = {"dcfs/foo_test.bzl", "dcfs/foo_test.cc",
                            "dcfs/BUILD.bazel"};
  options.tests_only_files = {"dcfs/foo_test.cc"};
  runner.answers[kQueryDcfs] = Exit(0, "");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.passed_with_cases, IsEmpty());
  EXPECT_THAT(report.red_by_case, Contains("//dcfs:foo_analysis_test"));
}

// A package that Bazel cannot load at either commit has no evaluation: the
// range is refused, not given no verdict, naming the package and the error and
// saying what to do (a BUILD file that uses what only the range's own macro or
// rule change adds does not load on the tree of the question), and the branch
// is restored.
TEST(CheckErrorsTest, AQueryOfALoopThatFailsIsARefusalNamingThePackage) {
  for (std::string_view sha : {kParentSha, kFirstSha}) {
    ScriptedRunner runner = LoopRunner();
    ScriptQuery(runner, kParentSha, {QueriedOldTest()});
    ScriptQuery(runner, kFirstSha, {QueriedOldTest()});
    runner.query_at_head[absl::StrCat(sha, "|", kQueryDcfs)] = Exit(
        1,
        "ERROR: /ws/dcfs/BUILD.bazel:5:1: no such attribute 'expected_skips' "
        "in '_tla_trace_test' rule\nERROR: package contains errors: dcfs\n");
    ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
    EXPECT_THAT(
        report.reasons,
        ElementsAre(AllOf(
            HasSubstr("the BUILD file of package dcfs does not load"),
            HasSubstr("no such attribute 'expected_skips'"),
            HasSubstr("land that macro or rule change first, by itself"))))
        << sha;
    EXPECT_EQ(LastCheckout(runner), "git checkout -q step-x");
  }
}

// A query of a loop's package that fails for a reason that is not the tree's
// (the admission tool refusing, a key) is no verdict.
TEST(CheckErrorsTest, AQueryOfALoopThatFailsForAnotherReasonIsNoVerdict) {
  for (std::string_view sha : {kParentSha, kFirstSha}) {
    ScriptedRunner runner = LoopRunner();
    ScriptQuery(runner, kParentSha, {QueriedOldTest()});
    ScriptQuery(runner, kFirstSha, {QueriedOldTest()});
    runner.query_at_head[absl::StrCat(sha, "|", kQueryDcfs)] =
        Exit(1, "ERROR: PERMISSION_DENIED: Missing API key\n");
    EXPECT_THAT(
        Check(runner, OptionsOf(runner)),
        StatusIs(absl::StatusCode::kInternal, HasSubstr("Missing API key")))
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
  // old_test loads the file but is not the slice's: it does not run.
  EXPECT_THAT(BazelTests(runner),
              ElementsAre(TestLine("//dcfs:foo_analysis_test")));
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
  // A *_test.bzl under testonly/ is a test file and no target. (A .bzl there
  // that is no *_test.bzl is a helper, code: BEFORE leaves it on BASE.)
  ScriptedRunner runner = BzlRunner();
  runner.answers[DiffTree()] = Exit(0,
                                    "A\tdcfs/testonly/helpers_test.bzl\n"
                                    "M\tdcfs/BUILD.bazel\n");
  ScriptLoads(runner, {"dcfs/testonly/helpers_test.bzl"}, {"dcfs"});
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
           "'//dcfs:unrelated_test' failed\n"
           "//dcfs:foo_analysis_test       FAILED TO BUILD\n"
           "//dcfs:old_test                NO STATUS\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails at the first")));
}

TEST(CheckTest,
     AFailureToBuildWithAnErrorNamingItCreditsATestOfAStarlarkSlice) {
  ScriptedRunner runner = BzlRunner();
  runner.test_results[kFirstSha] =
      Exit(1,
           "ERROR: /w/dcfs/BUILD.bazel:20:1: Analysis of target "
           "'//dcfs:foo_analysis_test' failed\n"
           "//dcfs:foo_analysis_test       FAILED TO BUILD\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              Not(Contains(HasSubstr("no test the slice adds fails"))));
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
  runner
      .answers[absl::StrCat("git -c core.quotePath=false diff-tree -p -U0 "
                            "--no-commit-id --no-renames --root ",
                            kFirstSha, " -- tools/BUILD.bazel")] =
      Exit(0, Hunk(kDefaultStartLine, kSliceLines));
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
        "//dcfs:foo_analysis_test       FAILED in 2 out of 3 in 1.0s\n",
        // A sharded test with the other shards served from the cache.
        "//dcfs:foo_analysis_test  (3/4 cached) FAILED in 1 out of 4 in "
        "4.8s\n"}) {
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
  // The gate has these run again at the tip.
  EXPECT_THAT(text, HasSubstr("\nran: //dcfs:foo_test\n"));
  EXPECT_THAT(text, HasSubstr("at first (111111111111): tests failed"));
  EXPECT_THAT(text, HasSubstr("  failing: FooTest.Works"));
  EXPECT_THAT(text, Not(HasSubstr("at last")));
}

// A slice whose first commit adds the case FooTest.New to dcfs/foo_test.cc
// (target //dcfs:foo_test) and only deletes the case BarTest.Gone from
// dcfs/bar_test.cc (target //dcfs:bar_test, whose own test.xml says it ran
// BarTest.Kept), and a run in which each target has its own outcome.
constexpr char kBarXml[] = "/out/k8-fastbuild/testlogs/dcfs/bar_test/test.xml";

ScriptedRunner TwoFilesRunner(std::string_view run_output, int exit_code = 1) {
  ScriptedRunner r = HappyRunner();
  r.answers[std::string("git -c core.quotePath=false diff-tree --no-commit-id "
                        "--name-status -r "
                        "--no-renames --root ") +
            kFirstSha] = Exit(0,
                              "A\tdcfs/foo_test.cc\n"
                              "M\tdcfs/bar_test.cc\n"
                              "M\tdcfs/BUILD.bazel\n");
  r.graph = {TestRule("//dcfs:foo_test", {"//dcfs:foo_test.cc"}),
             TestRule("//dcfs:bar_test", {"//dcfs:bar_test.cc"})};
  r.test_results[kFirstSha] = Exit(exit_code, std::string(run_output));
  r.test_results[kLastSha] =
      Exit(0,
           "//dcfs:foo_test                PASSED in 1s\n"
           "//dcfs:bar_test                PASSED in 1s\n");
  auto diff = [&](std::string_view file, std::string_view hunk) {
    r
        .answers[absl::StrCat("git -c core.quotePath=false diff-tree -p -U0 "
                              "--no-commit-id --no-renames "
                              "--root ",
                              kFirstSha, " -- ", file)] =
        Exit(0, absl::StrCat("diff --git a/", file, " b/", file, "\n", hunk));
  };
  diff("dcfs/foo_test.cc", kNewCaseHunk);
  r.answers[absl::StrCat("git show ", kFirstSha, ":dcfs/foo_test.cc")] =
      Exit(0, std::string(kCaseSource));
  // Only the header of FooTest-like BarTest.Gone goes: no case stays changed.
  diff("dcfs/bar_test.cc", "@@ -3,3 +2,0 @@\n-TEST(BarTest, Gone) {\n-}\n-\n");
  r.answers[absl::StrCat("git show ", kFirstSha, ":dcfs/bar_test.cc")] =
      Exit(0, "TEST(BarTest, Kept) {\n}\n");
  r.answers["bazel info bazel-testlogs"] =
      Exit(0, "/out/k8-fastbuild/testlogs\n");
  r.files[kBarXml] = CaseXml("BarTest.Stale");
  r.written_by_test[kBarXml] = CaseXml("BarTest.Kept");
  return r;
}

constexpr char kFooDoesNotBuild[] =
    "ERROR: /ws/dcfs/BUILD.bazel:3:1: Compiling dcfs/foo_test.cc failed\n"
    "//dcfs:foo_test                FAILED TO BUILD\n"
    "//dcfs:bar_test                PASSED in 1s\n";

TEST(CheckTest, EachTargetIsJudgedByItsOwnOutcomeWhenAnotherDidNotBuild) {
  // foo_test does not compile with an error that names its file: red. bar_test
  // built, passed, and its own test.xml says it ran no changed case: honest.
  ScriptedRunner runner = TwoFilesRunner(kFooDoesNotBuild);
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_EQ(report.at_first.outcome, Outcome::kBuildFailed);
}

TEST(CheckTest, ATargetThatRanAChangedCaseAndPassedIsRefusedBesideARedOne) {
  ScriptedRunner runner = TwoFilesRunner(kFooDoesNotBuild);
  // bar_test ran FooTest.New, a case the slice adds, and passed.
  runner.written_by_test[kBarXml] = CaseXml("FooTest.New");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              ElementsAre(AllOf(HasSubstr("//dcfs:bar_test passed at the first "
                                          "commit"),
                                HasSubstr("it ran FooTest.New"))));
}

TEST(CheckTest, ABuildFailureThatNamesNothingOfTheSliceIsNoVerdictWithTargets) {
  ScriptedRunner runner = TwoFilesRunner(
      "ERROR: Lost inputs no longer available remotely: bazel-out/x\n"
      "//dcfs:foo_test                FAILED TO BUILD\n"
      "//dcfs:bar_test                PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("name no test file or target")));
}

TEST(CheckTest,
     ARangeWhoseTargetsAllPassedOrTimedOutIsRefusedBesideABuildFailure) {
  // Nothing of the slice failed or failed to build with its name: bar_test
  // passed, foo_test has no status.
  ScriptedRunner runner = TwoFilesRunner(
      "ERROR: /ws/dcfs/BUILD.bazel:3:1: Compiling dcfs/foo_test.cc failed\n"
      "//dcfs:foo_test                NO STATUS\n"
      "//dcfs:bar_test                PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("//dcfs:foo_test did not fail")));
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test of the slice failed")));
}

TEST(CheckTest, ATimeoutBesideARedTargetIsRefused) {
  ScriptedRunner runner = TwoFilesRunner(
      "ERROR: /ws/dcfs/BUILD.bazel:3:1: Compiling dcfs/foo_test.cc failed\n"
      "//dcfs:foo_test                FAILED TO BUILD\n"
      "//dcfs:bar_test                TIMEOUT in 60.0s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("//dcfs:bar_test did not fail")));
}

// The options of TwoFilesRunner's slice where dcfs/bar_test.cc is changed only
// by tests-only commits.
Options BarIsTestsOnly(const ScriptedRunner &runner) {
  Options options = OptionsOf(runner);
  options.tests_only_files = {"dcfs/bar_test.cc"};
  return options;
}

// Both targets failed to build, but the one error names bar_test.cc only:
// foo_test's own error is not in it, so foo_test is not red, whether or not
// bar_test.cc is a tests-only file (a lenient file's error is no red for a
// required target).
constexpr char kOnlyBarDoesNotBuild[] =
    "ERROR: /ws/dcfs/BUILD.bazel:3:1: Compiling dcfs/bar_test.cc failed\n"
    "//dcfs:foo_test                FAILED TO BUILD\n"
    "//dcfs:bar_test                FAILED TO BUILD\n";

TEST(CheckTest, ATargetIsRedByBuildOnlyWhenAnErrorNamesItsOwnFiles) {
  ScriptedRunner runner = TwoFilesRunner(kOnlyBarDoesNotBuild);
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("//dcfs:foo_test did not fail")));
  ScriptedRunner lenient = TwoFilesRunner(kOnlyBarDoesNotBuild);
  ASSERT_OK_AND_ASSIGN(Report tests_only,
                       Check(lenient, BarIsTestsOnly(lenient)));
  EXPECT_THAT(tests_only.reasons,
              ElementsAre(HasSubstr("//dcfs:foo_test did not fail")));
}

TEST(CheckTest, ATargetWithAnotherLineThanFailedToBuildIsNotRedByBuild) {
  // foo_test was flaky (it passed on its retry) and bar_test did not build:
  // foo_test is not red because it printed no FAILED TO BUILD line.
  for (std::string_view line :
       {"//dcfs:foo_test                FLAKY, failed in 1 out of 2 in 3.0s\n",
        "//dcfs:foo_test                SKIPPED\n", ""}) {
    ScriptedRunner runner = TwoFilesRunner(absl::StrCat(
        "ERROR: /ws/dcfs/BUILD.bazel:3:1: Compiling dcfs/bar_test.cc failed\n"
        "//dcfs:bar_test                FAILED TO BUILD\n",
        line));
    ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
    EXPECT_THAT(report.reasons,
                Contains(HasSubstr("//dcfs:foo_test did not fail")))
        << line;
  }
}

TEST(CheckTest, AFixesTestThatPassedIsRefusedBesideARedBuildFailure) {
  ScriptedRunner runner = TwoFilesRunner(
      "ERROR: /ws/dcfs/BUILD.bazel:3:1: Compiling dcfs/foo_test.cc failed\n"
      "//dcfs:foo_test                FAILED TO BUILD\n"
      "//dcfs:bar_test                PASSED in 1s\n"
      "//dcfs:baz_test                PASSED in 1s\n");
  runner.graph.push_back(
      TestRule("//dcfs:baz_test", {"//dcfs:baz_test.cc"}, {"//dcfs:foo.cc"}));
  ASSERT_OK_AND_ASSIGN(
      Report report, Check(runner, FixesOptions(runner, {"//dcfs:baz_test"})));
  EXPECT_THAT(report.reasons, Contains(AllOf(HasSubstr("//dcfs:baz_test"),
                                             HasSubstr("must fail"))));
}

TEST(CheckTest, ATestsOnlyFileNeedNotFailButARequiredOneMust) {
  // foo_test fails to build; bar_test passes and ran the changed case. With
  // bar_test.cc a tests-only file it is not required to fail.
  ScriptedRunner runner = TwoFilesRunner(kFooDoesNotBuild);
  runner.answers[absl::StrCat(
      "git -c core.quotePath=false diff-tree -p -U0 --no-commit-id "
      "--no-renames --root ",
      kFirstSha, " -- dcfs/bar_test.cc")] =
      Exit(0,
           "diff --git a/dcfs/bar_test.cc b/dcfs/bar_test.cc\n"
           "@@ -1,0 +2,2 @@\n+TEST(BarTest, Added) {\n+}\n");
  runner.answers[absl::StrCat("git show ", kFirstSha, ":dcfs/bar_test.cc")] =
      Exit(0, "TEST(BarTest, Kept) {\n}\nTEST(BarTest, Added) {\n}\n");
  runner.written_by_test[kBarXml] = CaseXml("BarTest.Added");
  ASSERT_OK_AND_ASSIGN(Report refused, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(refused.reasons,
              Contains(HasSubstr("//dcfs:bar_test passed at the first")));
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, BarIsTestsOnly(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
}

TEST(CheckTest, ATestsOnlyFileDoesNotStandInForTheRequiredOnesRed) {
  // Only the tests-only file's target is red; the required target passed and
  // ran its new case: refused.
  ScriptedRunner runner = TwoFilesRunner(
      "ERROR: /ws/dcfs/BUILD.bazel:3:1: Compiling dcfs/bar_test.cc failed\n"
      "//dcfs:bar_test                FAILED TO BUILD\n"
      "//dcfs:foo_test                PASSED in 1s\n");
  runner.files["/out/k8-fastbuild/testlogs/dcfs/foo_test/test.xml"] =
      CaseXml("FooTest.Old");
  runner.written_by_test["/out/k8-fastbuild/testlogs/dcfs/foo_test/test.xml"] =
      CaseXml("FooTest.New");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, BarIsTestsOnly(runner)));
  EXPECT_THAT(report.reasons,
              Contains(AllOf(HasSubstr("//dcfs:foo_test passed at the first"),
                             HasSubstr("FooTest.New"))));
}

TEST(CheckTest, TestsOnlyFilesThatAllPassLeaveTheSliceRefused) {
  ScriptedRunner runner = TwoFilesRunner(
      "//dcfs:foo_test                PASSED in 1s\n"
      "//dcfs:bar_test                PASSED in 1s\n",
      0);
  Options options = OptionsOf(runner);
  options.tests_only_files = {"dcfs/foo_test.cc", "dcfs/bar_test.cc"};
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
  EXPECT_THAT(report.reasons, Contains(HasSubstr("every test passed")));
}

TEST(CheckTest, TheBazelOutputOfTheFirstRunIsKept) {
  ScriptedRunner runner = TwoFilesRunner(kFooDoesNotBuild);
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.at_first.output, HasSubstr("FAILED TO BUILD"));
}

// The tests-only variants of other runners.
TEST(CheckTest, AnOwnTargetThatReadsARequiredFileStaysRequired) {
  // foo_test.cc is tests-only, but foo_test also reads testdata/case.txt, a
  // file a code commit changes: foo_test is required, and passed. It reads the
  // file directly, or through a library (what TestsReading adds over a source).
  for (bool through_library : {false, true}) {
    ScriptedRunner runner = HappyRunner();
    runner.answers[std::string("git -c core.quotePath=false diff-tree "
                               "--no-commit-id --name-status -r "
                               "--no-renames --root ") +
                   kFirstSha] = Exit(0,
                                     "A\tdcfs/foo_test.cc\n"
                                     "A\tdcfs/g_test.cc\n"
                                     "A\tdcfs/testdata/case.txt\n"
                                     "M\tdcfs/BUILD.bazel\n");
    runner.graph = {TestRule("//dcfs:g_test", {"//dcfs:g_test.cc"})};
    if (through_library) {
      runner.graph.push_back(TestRule("//dcfs:foo_test", {"//dcfs:foo_test.cc"},
                                      {"//dcfs:golden_lib"}));
      runner.graph.push_back({.name = "//dcfs:golden_lib",
                              .inputs = {"//dcfs:testdata/case.txt"},
                              .is_test = false});
    } else {
      runner.graph.push_back(TestRule("//dcfs:foo_test", {"//dcfs:foo_test.cc"},
                                      {"//dcfs:testdata/case.txt"}));
    }
    runner.test_results[kFirstSha] =
        Exit(kBazelTestsFailed,
             "//dcfs:foo_test                PASSED in 1s\n"
             "//dcfs:g_test                  FAILED in 1s\n");
    Options options = OptionsOf(runner);
    options.tests_only_files = {"dcfs/foo_test.cc", "dcfs/g_test.cc"};
    ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
    EXPECT_THAT(report.reasons,
                Contains(HasSubstr("//dcfs:foo_test passed at the first")))
        << through_library;
    // Reading no required file, it is lenient and the range passes.
    options.tests_only_files = {"dcfs/foo_test.cc", "dcfs/g_test.cc",
                                "dcfs/testdata/case.txt"};
    ASSERT_OK_AND_ASSIGN(Report lenient, Check(runner, options));
    EXPECT_TRUE(lenient.Accepted()) << FormatReport(lenient);
  }
}

// Where the second statement of the BUILD file the tests below script starts.
constexpr int kLaterRuleLine = 20;

// The range changes dcfs/foo_test.cc and dcfs/z_test.cc and adds
// dcfs/testdata/x_helper.cc, which BASE's graph has no reader of. In
// dcfs/BUILD.bazel, foo_test and z_test are cc_tests with their own sources;
// the range's BUILD edit adds the helper to foo_test's srcs when
// `attach_to_foo`, and changes nothing else.
ScriptedRunner AttachRunner(bool attach_to_foo) {
  ScriptedRunner r = HappyRunner();
  r.answers[std::string("git -c core.quotePath=false diff-tree --no-commit-id "
                        "--name-status -r "
                        "--no-renames --root ") +
            kFirstSha] = Exit(0,
                              "M\tdcfs/foo_test.cc\n"
                              "M\tdcfs/z_test.cc\n"
                              "A\tdcfs/testdata/x_helper.cc\n"
                              "M\tdcfs/BUILD.bazel\n");
  r.graph = {TestRule("//dcfs:foo_test", {"//dcfs:foo_test.cc"}),
             TestRule("//dcfs:z_test", {"//dcfs:z_test.cc"})};
  FileRule foo = {.kind = "cc_test",
                  .name = "foo_test",
                  .srcs = std::vector<std::string>{"foo_test.cc"},
                  .line = 1};
  FileRule z = {.kind = "cc_test",
                .name = "z_test",
                .srcs = std::vector<std::string>{"z_test.cc"},
                .line = kLaterRuleLine};
  ScriptBuildFile(r, kParentSha, "dcfs", {foo, z});
  if (attach_to_foo) {
    foo.srcs = std::vector<std::string>{"foo_test.cc", "testdata/x_helper.cc"};
  }
  ScriptBuildFile(r, kFirstSha, "dcfs", {foo, z});
  r.test_results[kFirstSha] = Exit(
      1,
      "ERROR: /ws/dcfs/BUILD.bazel:3:1: Compiling dcfs/testdata/x_helper.cc "
      "failed\n"
      "//dcfs:foo_test                FAILED TO BUILD\n"
      "//dcfs:z_test                  FAILED TO BUILD\n");
  return r;
}

TEST(CheckTest, AFileTheRangeAttachesToATargetIsRedOnlyForThatTarget) {
  // The BUILD edit touches only foo_test's statement: foo_test is red by the
  // helper's error, z_test, of the same package, is not.
  ScriptedRunner runner = AttachRunner(true);
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("//dcfs:z_test did not fail")));
  // With z_test failing on its own, the range is accepted.
  runner = AttachRunner(true);
  runner.test_results[kFirstSha] = Exit(
      1,
      "ERROR: /ws/dcfs/BUILD.bazel:3:1: Compiling dcfs/testdata/x_helper.cc "
      "failed\n//dcfs:foo_test                FAILED TO BUILD\n"
      "//dcfs:z_test                  FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report accepted, Check(runner, OptionsOf(runner)));
  EXPECT_TRUE(accepted.Accepted()) << FormatReport(accepted);
}

TEST(CheckTest, AFileNoBuildStatementAttachesIsNoTargetsOwn) {
  ScriptedRunner runner = AttachRunner(false);
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("//dcfs:foo_test did not fail")));
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("//dcfs:z_test did not fail")));
}

TEST(CheckTest, ANewTestsOwnFileIsNoOtherTargetsOwn) {
  // foo_test's statement changes (it takes the helper), and a new test,
  // //dcfs:new_test, has its own source dcfs/testdata/x2.cc; the only error
  // names x2.cc, which is new_test's, not foo_test's.
  ScriptedRunner runner = AttachRunner(true);
  runner.answers[std::string("git -c core.quotePath=false diff-tree "
                             "--no-commit-id --name-status -r "
                             "--no-renames --root ") +
                 kFirstSha] = Exit(0,
                                   "M\tdcfs/foo_test.cc\n"
                                   "A\tdcfs/testdata/x_helper.cc\n"
                                   "A\tdcfs/testdata/x2.cc\n"
                                   "M\tdcfs/BUILD.bazel\n");
  runner.graph.pop_back();
  FileRule foo = {.kind = "cc_test",
                  .name = "foo_test",
                  .srcs = std::vector<std::string>{"foo_test.cc"},
                  .line = 1};
  ScriptBuildFile(runner, kParentSha, "dcfs", {foo});
  foo.srcs = std::vector<std::string>{"foo_test.cc", "testdata/x_helper.cc"};
  ScriptBuildFile(runner, kFirstSha, "dcfs",
                  {foo,
                   {.kind = "cc_test",
                    .name = "new_test",
                    .srcs = std::vector<std::string>{"testdata/x2.cc"},
                    .line = kLaterRuleLine}});
  runner.test_results[kFirstSha] = Exit(
      1,
      "ERROR: /ws/dcfs/BUILD.bazel:3:1: Compiling dcfs/testdata/x2.cc failed\n"
      "//dcfs:foo_test                FAILED TO BUILD\n"
      "//dcfs:new_test                FAILED TO BUILD\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("//dcfs:foo_test did not fail")));
}

TEST(CheckTest, ATargetARequiredFileIsAttachedToStaysRequired) {
  // A code commit adds x_helper.cc and attaches it to foo_test in the BUILD
  // file; tests-only commits change foo_test.cc and g_test.cc. foo_test reads
  // the required helper, so it must fail: it passed.
  ScriptedRunner runner = AttachRunner(true);
  runner.answers[std::string("git -c core.quotePath=false diff-tree "
                             "--no-commit-id --name-status -r "
                             "--no-renames --root ") +
                 kFirstSha] = Exit(0,
                                   "M\tdcfs/foo_test.cc\n"
                                   "M\tdcfs/z_test.cc\n"
                                   "A\tdcfs/testdata/x_helper.cc\n"
                                   "M\tdcfs/BUILD.bazel\n");
  runner.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_test                PASSED in 1s\n"
           "//dcfs:z_test                  FAILED in 1s\n");
  Options options = OptionsOf(runner);
  options.tests_only_files = {"dcfs/foo_test.cc", "dcfs/z_test.cc"};
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("//dcfs:foo_test passed at the first")));
}

// A code commit that changes no test file of its own; the tests-only commit
// adds g1_test and g2_test.
ScriptedRunner CodeOnlyRunner(std::string_view first_run, int exit_code) {
  ScriptedRunner r = HappyRunner();
  r.answers[std::string("git -c core.quotePath=false diff-tree --no-commit-id "
                        "--name-status -r "
                        "--no-renames --root ") +
            kFirstSha] = Exit(0,
                              "A\tdcfs/g1_test.cc\n"
                              "A\tdcfs/g2_test.cc\n"
                              "M\tdcfs/BUILD.bazel\n");
  r.graph = {TestRule("//dcfs:g1_test", {"//dcfs:g1_test.cc"}),
             TestRule("//dcfs:g2_test", {"//dcfs:g2_test.cc"})};
  r.test_results[kFirstSha] = Exit(exit_code, std::string(first_run));
  return r;
}

// A harness commit and a tests-only commit that adds the tests: the tests need
// not fail (passing is no refusal), but one that fails is the question's red,
// by case or by build, and a question whose lenient tests all pass has none.
Options TestsOnlyQuestion(const ScriptedRunner &runner) {
  Options options = OptionsOf(runner);
  options.question_mode = true;
  options.required_files = {"dcfs/g1_test.cc", "dcfs/g2_test.cc",
                            "dcfs/BUILD.bazel"};
  options.tests_only_files = {"dcfs/g1_test.cc", "dcfs/g2_test.cc"};
  return options;
}

// Whether the question counts a red by build of a test whose file the commit
// changes from `before` to `after` (`hunk` is the diff of it): it does iff a
// case's code changed (a case is compared with the case of that name before,
// comments and whitespace apart).
bool CaseCodeHeld(std::string_view file, std::string_view before,
                  std::string_view after, std::string_view hunk);

// The same for a shell test (compared byte for byte).
bool CaseHeldInShell(std::string_view before, std::string_view after,
                     std::string_view hunk) {
  return CaseCodeHeld("dcfs/t_test.sh", before, after, hunk);
}

bool CaseCodeHeld(std::string_view file, std::string_view before,
                  std::string_view after, std::string_view hunk) {
  ScriptedRunner runner = EditedTestRunner(file, "t_test", true);
  ScriptEdit(runner, file, hunk, after, before);
  absl::StatusOr<Report> report =
      Check(runner, EditedTestOptions(runner, file));
  if (!report.ok()) {
    ADD_FAILURE() << report.status();
    return false;
  }
  // Not held: the target is red by build, listed as not counted, and the
  // question is refused for it.
  if (!report->Accepted()) {
    EXPECT_THAT(report->red_uncounted, ElementsAre("//dcfs:t_test"))
        << FormatReport(*report);
    EXPECT_THAT(report->red_by_build, IsEmpty());
  }
  return report->Accepted();
}

TEST(CaseCodeTest, ACodeChangeAfterACommentNamingAGlobIsChanged) {
  // dcfs/device_id_test.cc: a `//` comment with `fs/btrfs/*.c` opens no block.
  EXPECT_TRUE(CaseCodeHeld(
      "dcfs/t_test.cc",
      "// the btrfs code is fs/btrfs/*.c\nTEST(A, B) {\n  Call(1);\n}\n",
      "// the btrfs code is fs/btrfs/*.c\nTEST(A, B) {\n  Call(2);\n}\n",
      "@@ -3 +3 @@\n-  Call(1);\n+  Call(2);\n"));
}

TEST(CaseCodeTest, ACodeChangeAfterAStringHoldingASlashStarIsChanged) {
  EXPECT_TRUE(CaseCodeHeld(
      "dcfs/t_test.cc", "TEST(A, B) {\n  Use(R\"(a\"/*)\");\n  Call(1);\n}\n",
      "TEST(A, B) {\n  Use(R\"(a\"/*)\");\n  Call(2);\n}\n",
      "@@ -3 +3 @@\n-  Call(1);\n+  Call(2);\n"));
  EXPECT_TRUE(CaseCodeHeld("dcfs/t_test.cc",
                           "TEST(A, B) {\n  Use(\"a/*\");\n  Call(1);\n}\n",
                           "TEST(A, B) {\n  Use(\"a/*\");\n  Call(2);\n}\n",
                           "@@ -3 +3 @@\n-  Call(1);\n+  Call(2);\n"));
}

TEST(CaseCodeTest, CodeAfterTheEndOfABlockCommentOnItsLineIsChanged) {
  EXPECT_TRUE(CaseCodeHeld("dcfs/t_test.cc",
                           "TEST(A, B) {\n  /* c\n  */ Call(3);\n}\n",
                           "TEST(A, B) {\n  /* c\n  */ Call(4);\n}\n",
                           "@@ -3 +3 @@\n-  */ Call(3);\n+  */ Call(4);\n"));
}

TEST(CaseCodeTest, CommentingOutOrDeletingACodeLineIsChanged) {
  EXPECT_TRUE(CaseCodeHeld("dcfs/t_test.cc", "TEST(A, B) {\n  Call(1);\n}\n",
                           "TEST(A, B) {\n  // Call(1);\n}\n",
                           "@@ -2 +2 @@\n-  Call(1);\n+  // Call(1);\n"));
  EXPECT_TRUE(CaseCodeHeld(
      "dcfs/t_test.cc", "TEST(A, B) {\n  Call(1);\n  Call(2);\n}\n",
      "TEST(A, B) {\n  Call(1);\n}\n", "@@ -3 +2,0 @@\n-  Call(2);\n"));
}

TEST(CaseCodeTest, ADereferenceIsCode) {
  EXPECT_TRUE(CaseCodeHeld("dcfs/t_test.cc", "TEST(A, B) {\n  *out = 1;\n}\n",
                           "TEST(A, B) {\n  *out = 2;\n}\n",
                           "@@ -2 +2 @@\n-  *out = 1;\n+  *out = 2;\n"));
}

TEST(CaseCodeTest, AnEditOfCommentsInsideABodyIsNotAChange) {
  // `//`, `/* */` (several lines, with a `*` continuation) and a moved comment.
  EXPECT_FALSE(CaseCodeHeld("dcfs/t_test.cc",
                            "TEST(A, B) {\n  // old\n  Call(1);\n}\n",
                            "TEST(A, B) {\n  // new\n  Call(1);\n}\n",
                            "@@ -2 +2 @@\n-  // old\n+  // new\n"));
  EXPECT_FALSE(CaseCodeHeld(
      "dcfs/t_test.cc", "TEST(A, B) {\n  /* old\n   * text */\n  Call(1);\n}\n",
      "TEST(A, B) {\n  /* new\n   * text */\n  Call(1);\n}\n",
      "@@ -2,2 +2,2 @@\n-  /* old\n-   * text */\n+  /* new\n+   * text */\n"));
  EXPECT_FALSE(CaseCodeHeld(
      "dcfs/t_test.cc", "TEST(A, B) {\n  // note\n  Call(1);\n}\n",
      "TEST(A, B) {\n  Call(1);\n  // note\n}\n",
      "@@ -2,2 +2,2 @@\n-  // note\n-  Call(1);\n+  Call(1);\n+  // note\n"));
}

TEST(CaseCodeTest, APythonCaseIsComparedByteForByte) {
  // Indentation is syntax: `g()` moved out of a `with` block.
  EXPECT_TRUE(CaseCodeHeld(
      "dcfs/x_test.py",
      "class T(unittest.TestCase):\n  def test_a(self):\n    with a:\n"
      "        f()\n        g()\n",
      "class T(unittest.TestCase):\n  def test_a(self):\n    with a:\n"
      "        f()\n    g()\n",
      "@@ -5 +5 @@\n-        g()\n+    g()\n"));
  // A comment, a docstring and a string are all text of the case.
  EXPECT_TRUE(CaseCodeHeld(
      "dcfs/x_test.py",
      "class T(unittest.TestCase):\n  def test_a(self):\n    # old\n"
      "    pass\n",
      "class T(unittest.TestCase):\n  def test_a(self):\n    # new\n"
      "    pass\n",
      "@@ -3 +3 @@\n-    # old\n+    # new\n"));
}

TEST(CaseCodeTest, AShellFileIsComparedByteForByte) {
  EXPECT_TRUE(
      CaseHeldInShell("a\nb\n", "a b\n", "@@ -1,2 +1 @@\n-a\n-b\n+a b\n"));
  EXPECT_TRUE(CaseHeldInShell("cat <<EOF\n# data 1\nEOF\n",
                              "cat <<EOF\n# data 2\nEOF\n",
                              "@@ -2 +2 @@\n-# data 1\n+# data 2\n"));
  EXPECT_TRUE(CaseHeldInShell("cat <<EOF\nit's\nEOF\necho 1\n",
                              "cat <<EOF\nit's\nEOF\necho 2\n",
                              "@@ -4 +4 @@\n-echo 1\n+echo 2\n"));
}

TEST(CaseCodeTest, ALiteralOfACaseIsComparedByteForByte) {
  // Whitespace and a `//` or `/*` inside a literal is its text.
  EXPECT_TRUE(CaseCodeHeld("dcfs/t_test.cc",
                           "TEST(A, B) {\n  f(\"a  b\");\n}\n",
                           "TEST(A, B) {\n  f(\"a b\");\n}\n",
                           "@@ -2 +2 @@\n-  f(\"a  b\");\n+  f(\"a b\");\n"));
  // L'"' is a character literal (not a digit separator after a letter): the
  // `//` of the string after it starts no comment, and g(2) is a change.
  EXPECT_TRUE(CaseCodeHeld("dcfs/t_test.cc",
                           "TEST(A, B) {\n  f(L'\"', \"http://x\"); g(1);\n}\n",
                           "TEST(A, B) {\n  f(L'\"', \"http://x\"); g(2);\n}\n",
                           "@@ -2 +2 @@\n-  f(L'\"', \"http://x\"); g(1);\n"
                           "+  f(L'\"', \"http://x\"); g(2);\n"));
  // A digit separator is one only inside a number.
  EXPECT_TRUE(CaseCodeHeld("dcfs/t_test.cc",
                           "TEST(A, B) {\n  f(1'000); // c\n  g(1);\n}\n",
                           "TEST(A, B) {\n  f(1'000); // c\n  g(2);\n}\n",
                           "@@ -3 +3 @@\n-  g(1);\n+  g(2);\n"));
  // A comment after a number with a separator is no change.
  EXPECT_FALSE(CaseCodeHeld(
      "dcfs/t_test.cc", "TEST(A, B) {\n  f(1'000); // c\n  g(1);\n}\n",
      "TEST(A, B) {\n  f(1'000); // d\n  g(1);\n}\n",
      "@@ -2 +2 @@\n-  f(1'000); // c\n+  f(1'000); // d\n"));
  // Whitespace between tokens is no change.
  EXPECT_FALSE(CaseCodeHeld("dcfs/t_test.cc", "TEST(A, B) {\n  f(1, 2);\n}\n",
                            "TEST(A, B) {\n  f(1,    2);\n}\n",
                            "@@ -2 +2 @@\n-  f(1, 2);\n+  f(1,    2);\n"));
}

// A product commit's test, run in the harness question, may fail there and not
// count: the product question must show it.
TEST(QuestionTest, AProductCommitsTestThatFailsHereIsNotCounted) {
  ScriptedRunner runner = CodeOnlyRunner(
      "//dcfs:g1_test FAILED in 1s\n"
      "//dcfs:g2_test PASSED in 1s\n",
      kBazelTestsFailed);
  runner.answers[kQueryDcfs] = Exit(0, "");
  Options options = TestsOnlyQuestion(runner);
  options.uncounted_files = {"dcfs/g1_test.cc"};
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
  EXPECT_FALSE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_uncounted, ElementsAre("//dcfs:g1_test"));
  EXPECT_THAT(report.red_by_case, IsEmpty());
}

// A product commit's test that also reads a file a tests-only commit changes
// (a data file) is still a product commit's test: its case source decides.
TEST(QuestionTest, AProductCommitsTestReadingAnotherCommitsDataIsNotCounted) {
  ScriptedRunner runner = CodeOnlyRunner(
      "//dcfs:g1_test FAILED in 1s\n"
      "//dcfs:g2_test PASSED in 1s\n",
      kBazelTestsFailed);
  runner.answers[DiffTree()] = Exit(0,
                                    "A\tdcfs/g1_test.cc\n"
                                    "A\tdcfs/g2_test.cc\n"
                                    "A\tdcfs/testdata/d.txt\n"
                                    "M\tdcfs/BUILD.bazel\n");
  runner.graph = {TestRule("//dcfs:g1_test", {"//dcfs:g1_test.cc"},
                           {"//dcfs:testdata/d.txt"}),
                  TestRule("//dcfs:g2_test", {"//dcfs:g2_test.cc"})};
  runner.answers[kQueryDcfs] = Exit(0, "");
  Options options = TestsOnlyQuestion(runner);
  options.required_files.emplace_back("dcfs/testdata/d.txt");
  options.tests_only_files.emplace_back("dcfs/testdata/d.txt");
  options.uncounted_files = {"dcfs/g1_test.cc"};
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
  EXPECT_FALSE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_uncounted, ElementsAre("//dcfs:g1_test"));
  EXPECT_THAT(report.red_by_case, IsEmpty());
}

// A Starlark test source is a case source: a target of a product commit's
// *_test.bzl is uncounted in the harness question like one of a .cc.
TEST(QuestionTest, AProductCommitsStarlarkTestIsNotCountedHere) {
  ScriptedRunner runner = StarlarkBesideTestsRunner();
  runner.answers[kQueryDcfs] = Exit(0, "");
  Options options = OptionsOf(runner);
  options.question_mode = true;
  options.required_files = {"dcfs/foo_test.bzl", "dcfs/BUILD.bazel"};
  options.tests_only_files = {"dcfs/foo_test.bzl"};
  options.uncounted_files = {"dcfs/foo_test.bzl"};
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
  EXPECT_FALSE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_uncounted, Contains("//dcfs:foo_analysis_test"));
  EXPECT_THAT(report.red_by_case, IsEmpty());
}

TEST(QuestionTest, ALenientTestThatFailsIsTheQuestionsRed) {
  ScriptedRunner runner = CodeOnlyRunner(
      "//dcfs:g1_test FAILED in 1s\n"
      "//dcfs:g2_test PASSED in 1s\n",
      kBazelTestsFailed);
  runner.answers[kQueryDcfs] = Exit(0, "");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, TestsOnlyQuestion(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_case, ElementsAre("//dcfs:g1_test"));
  EXPECT_THAT(report.reasons, IsEmpty());
}

TEST(QuestionTest, ALenientTestThatCannotBuildIsTheQuestionsRedByBuild) {
  ScriptedRunner runner = CodeOnlyRunner(
      "ERROR: /ws/dcfs/g1_test.cc:1:1: Compiling dcfs/g1_test.cc failed: "
      "(Exit 1): clang failed\n"
      "dcfs/g1_test.cc:1:1: error: unknown type name 'Foo'\n"
      "//dcfs:g1_test FAILED TO BUILD\n"
      "//dcfs:g2_test PASSED in 1s\n",
      1);
  runner.answers[kQueryDcfs] = Exit(0, "");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, TestsOnlyQuestion(runner)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.red_by_build, ElementsAre("//dcfs:g1_test"));
}

// What Bazel printed for E's harness question (a real run, 2026-12-13): every
// result was up to date, so it listed no target, only "Executed 0 out of 2
// tests: 2 tests pass." The targets passed: they were not left unfinished.
TEST(QuestionTest, ARunThatListsNoTargetAndExitsZeroPassedThem) {
  ScriptedRunner runner =
      CodeOnlyRunner("Executed 0 out of 2 tests: 2 tests pass.\n", 0);
  runner.answers[kQueryDcfs] = Exit(0, "");
  Options options = TestsOnlyQuestion(runner);
  options.tests_only_files.clear();
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
  EXPECT_THAT(report.at_first.passed,
              UnorderedElementsAre("//dcfs:g1_test", "//dcfs:g2_test"));
  EXPECT_THAT(report.reasons, Not(Contains(HasSubstr("did not finish"))));
}

TEST(QuestionTest, LenientTestsThatAllPassGiveTheQuestionNoRed) {
  ScriptedRunner runner = CodeOnlyRunner(
      "//dcfs:g1_test PASSED in 1s\n"
      "//dcfs:g2_test PASSED in 1s\n",
      0);
  runner.answers[kQueryDcfs] = Exit(0, "");
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, TestsOnlyQuestion(runner)));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no required target of the question is red")));
}

TEST(CheckTest, ARangeOfTestsOnlyFilesNeedsOneRedTestAndNoMore) {
  Options options;
  {
    ScriptedRunner runner = CodeOnlyRunner(
        "//dcfs:g1_test                 FAILED in 1s\n"
        "//dcfs:g2_test                 PASSED in 1s\n",
        kBazelTestsFailed);
    options = OptionsOf(runner);
    options.tests_only_files = {"dcfs/g1_test.cc", "dcfs/g2_test.cc"};
    ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
    EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  }
  ScriptedRunner none = CodeOnlyRunner(
      "//dcfs:g1_test                 PASSED in 1s\n"
      "//dcfs:g2_test                 PASSED in 1s\n",
      0);
  ASSERT_OK_AND_ASSIGN(Report report, Check(none, options));
  EXPECT_THAT(report.reasons, Contains(HasSubstr("every test passed")));
}

TEST(CheckTest, ASkippedTestsOnlyTargetRefusesNothing) {
  // bar_test.cc is tests-only and its target is incompatible with the
  // configuration; foo_test fails.
  ScriptedRunner runner =
      TwoFilesRunner(IncompatibleNotice("//dcfs:bar_test") +
                     "//dcfs:foo_test                FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report refused, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(refused.reasons,
              Contains(AllOf(HasSubstr("//dcfs:bar_test"),
                             HasSubstr("run it under its config"))));
  ScriptedRunner lenient =
      TwoFilesRunner(IncompatibleNotice("//dcfs:bar_test") +
                     "//dcfs:foo_test                FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report, Check(lenient, BarIsTestsOnly(lenient)));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
}

// A slice that adds dcfs/foo_test.cc (foo_test, which fails) and, in
// dcfs/BUILD.bazel, //dcfs:new_test, which reads dcfs/testdata/new_case.cfg
// and passes.
ScriptedRunner NewPassingTargetRunner() {
  ScriptedRunner r = NewTargetRunner();
  r.answers[DiffTree()] = Exit(0,
                               "A\tdcfs/foo_test.cc\n"
                               "A\tdcfs/testdata/new_case.cfg\n"
                               "M\tdcfs/BUILD.bazel\n");
  r.graph.push_back(TestRule("//dcfs:foo_test", {"//dcfs:foo_test.cc"}));
  r.test_results[kFirstSha] =
      Exit(kBazelTestsFailed,
           "//dcfs:foo_test                FAILED in 1s\n"
           "//dcfs:new_test                PASSED in 1s\n");
  return r;
}

TEST(CheckTest, ANewTestOfATestsOnlyBuildFileNeedNotFail) {
  ScriptedRunner runner = NewPassingTargetRunner();
  ASSERT_OK_AND_ASSIGN(Report refused, Check(runner, OptionsOf(runner)));
  EXPECT_THAT(refused.reasons,
              Contains(HasSubstr("//dcfs:new_test passed at the first")));
  Options options = OptionsOf(runner);
  options.tests_only_files = {"dcfs/BUILD.bazel", "dcfs/testdata/new_case.cfg"};
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
}

TEST(CheckTest, ANewTestThatReadsARequiredFileStaysRequired) {
  // The BUILD file is tests-only, but new_case.cfg is changed by a code
  // commit: new_test reads it, so it must fail.
  ScriptedRunner runner = NewPassingTargetRunner();
  Options options = OptionsOf(runner);
  options.tests_only_files = {"dcfs/BUILD.bazel"};
  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, options));
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("//dcfs:new_test passed at the first")));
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
