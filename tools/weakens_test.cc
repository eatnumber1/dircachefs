// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Unit tests of the test-weakening check (tools/weakens.h) over a scripted
// runner: no git is run.
#include "tools/weakens.h"

#include <algorithm>
#include <cstddef>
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
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/command_runner.h"
#include "tools/test_needs_vocabulary.h"
#include "tools/weakens_build.h"
#include "tools/weakens_input_keys.h"
#include "tools/weakens_rosters.h"
#include "tools/weakens_skips.h"
#include "tools/weakens_strict.h"

namespace dcfs {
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

// The two commits of the scripted slice: the first (kFirst) is the slice's
// base commit, the last (kLast) the one under test.
constexpr char kFirst[] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
constexpr char kLast[] = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";

CommandResult Exit(int exit_code, std::string output = "") {
  return {.exit_code = exit_code, .output = std::move(output)};
}

// A runner that answers the scripted command lines (the argv joined with
// spaces) and makes every other command an internal error, so a command the
// check did not expect is a test failure and not a silent pass.
class ScriptedRunner : public CommandRunner {
 public:
  absl::StatusOr<CommandResult> Run(
      std::span<const std::string> argv) override {
    std::string line = absl::StrJoin(argv, " ");
    // A command asked again may answer otherwise (`again`).
    bool repeated = !asked_before.insert(line).second;
    if (auto second = again.find(line); repeated && second != again.end()) {
      return second->second;
    }
    if (std::optional<CommandResult> base = AtBase(line)) {
      return *base;
    }
    if (auto at = answers.find(line); at != answers.end()) return at->second;
    return absl::InternalError("unscripted command: " + line);
  }

  absl::flat_hash_map<std::string, CommandResult> answers;
  // What a command answers the second time it is asked, and the commands
  // asked so far.
  absl::flat_hash_map<std::string, CommandResult> again;
  absl::flat_hash_set<std::string> asked_before;
  // The lines each file's diff removes, by path: what the slice's base has of
  // a file when no test scripts it.
  absl::flat_hash_map<std::string, std::string> removed;

 private:
  // The answer to `git show kFirst^:PATH`, the file at the slice's base, when
  // `line` is that command and no test scripts it: the file at kLast's
  // parent when a test scripts that (the slice's first commit then changes
  // nothing), else the lines the last commit's diff removes.
  std::optional<CommandResult> AtBase(std::string_view line) const {
    std::string prefix = absl::StrCat("git show ", kFirst, "^:");
    if (!absl::ConsumePrefix(&line, prefix) ||
        answers.contains(absl::StrCat(prefix, line))) {
      return std::nullopt;
    }
    if (auto at = answers.find(absl::StrCat("git show ", kLast, "^:", line));
        at != answers.end() && at->second.exit_code == 0) {
      return at->second;
    }
    if (auto at = removed.find(line); at != removed.end()) {
      return Exit(0, at->second);
    }
    return std::nullopt;
  }
};

// The options of a check of kFirst..kLast.
WeakensOptions MakeOptions() { return {.first = kFirst, .last = kLast}; }

// git's exit code for a fatal error, a path not in the revision it shows
// among them.
constexpr int kFatal = 128;

// The `git show` of a file the slice reads: its text at kLast's parent (`old`)
// or at kLast.
std::string ShowFile(bool old, std::string_view path) {
  return absl::StrCat("git show ", kLast, old ? "^:" : ":", path);
}

// git's answer to ShowFile for a path not in the revision (git 2.43).
CommandResult NoSuchPath(bool old, std::string_view path) {
  return Exit(kFatal,
              absl::StrCat("fatal: path '", path, "' does not exist in '",
                           kLast, old ? "^" : "", "'\n"));
}

// The `git show` of a file at the slice's base, the parent of kFirst.
std::string ShowBase(std::string_view path) {
  return absl::StrCat("git show ", kFirst, "^:", path);
}

// The scripted answers for a slice whose first commit changes nothing and
// whose last commit is `diff` with the message `message`.
ScriptedRunner TwoCommits(std::string diff, std::string message) {
  ScriptedRunner r;
  // Each file the diff changes, read whole to see what its hunks start
  // inside: absent at both commits unless a test says.
  if (absl::StatusOr<std::vector<FileDiff>> files = ParseWeakensDiff(diff);
      files.ok()) {
    for (const FileDiff &file : *files) {
      r.answers[ShowFile(true, file.path)] = NoSuchPath(true, file.path);
      r.answers[ShowFile(false, file.path)] = NoSuchPath(false, file.path);
      // The base has what the diff removes, as the slice's first commit
      // changes nothing.
      std::string &removed = r.removed[file.path];
      for (const DiffHunk &hunk : file.hunks) {
        for (const DiffHunkLine &line : hunk.lines) {
          if (line.marker == '-') absl::StrAppend(&removed, line.text, "\n");
        }
      }
    }
  }
  r.answers[absl::StrCat("git ls-tree -r --name-only ", kLast)] = Exit(0, "");
  r.answers["git rev-parse --verify " + std::string(kFirst) + "^{commit}"] =
      Exit(0, kFirst);
  r.answers["git rev-parse --verify " + std::string(kLast) + "^{commit}"] =
      Exit(0, kLast);
  r.answers["git rev-list --reverse " + std::string(kFirst) + ".." + kLast] =
      Exit(0, std::string(kLast) + "\n");
  r.answers[std::string("git diff-tree -p -U0 --no-commit-id --no-renames "
                        "--root ") +
            kFirst] = Exit(0, "");
  r.answers[std::string("git diff-tree -p -U0 --no-commit-id --no-renames "
                        "--root ") +
            kLast] = Exit(0, std::move(diff));
  r.answers[std::string("git log -1 --format=%B ") + kLast] =
      Exit(0, std::move(message));
  r.answers[std::string("git log -1 --format=%B ") + kFirst] =
      Exit(0, "1.0: the base\n");
  r.answers[absl::StrCat("git log -1 --format=%as ", kLast)] =
      Exit(0, "2026-12-24\n");
  r.answers[absl::StrCat("git log -1 --format=%as ", kFirst)] =
      Exit(0, "2026-12-24\n");
  return r;
}

// A diff that deletes the whole test file.
constexpr char kDeletedFileDiff[] =
    "diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
    "deleted file mode 100644\n"
    "index 1234567..0000000\n"
    "--- a/dcfs/foo_test.cc\n"
    "+++ /dev/null\n"
    "@@ -1,3 +0,0 @@\n"
    "-TEST_F(FooTest, Works) {\n"
    "-  EXPECT_EQ(a, 42);\n"
    "-}\n";

TEST(Weakens, ADeletedTestCaseIsAFinding) {
  ScriptedRunner runner =
      TwoCommits(kDeletedFileDiff, "1.1: delete the test\n");

  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));

  EXPECT_FALSE(report.Accepted());
  ASSERT_EQ(report.commits.size(), 1);
  const WeakensCommit &commit = report.commits[0];
  EXPECT_EQ(commit.id, kLast);
  ASSERT_EQ(commit.findings.size(), 1);
  const WeakensFinding &finding = commit.findings[0];
  EXPECT_EQ(finding.kind, WeakensFindingKind::kDeletedTest);
  EXPECT_EQ(finding.name, "FooTest.Works");
  EXPECT_EQ(finding.file, "dcfs/foo_test.cc");
  EXPECT_EQ(finding.line, 1);
  EXPECT_EQ(finding.old_text, "TEST_F(FooTest, Works) {");
  EXPECT_THAT(finding.new_text, IsEmpty());
}

// The expected values of FooTest.Works through the slice, the line of its
// EXPECT, and the commits of the two-commit slices.
constexpr int kExpectLine = 2;
constexpr int kBaseValue = 42;
constexpr int kNextValue = 43;
constexpr int kLastValue = 44;
constexpr size_t kRangeCommits = 2;
constexpr char kFooFile[] = "dcfs/foo_test.cc";
constexpr char kDiffTreePrefix[] =
    "git diff-tree -p -U0 --no-commit-id --no-renames --root ";

// A diff of dcfs/foo_test.cc that changes the line `at` (the EXPECT
// FooTest.Works) from `from` to `to`.
std::string ChangeExpect(int at, int from, int to) {
  return absl::StrCat(
      "diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
      "index 1234567..89abcde\n"
      "--- a/dcfs/foo_test.cc\n"
      "+++ b/dcfs/foo_test.cc\n"
      "@@ -",
      at, ",1 +", at, ",1 @@\n-  EXPECT_LE(count, ", from,
      ");\n+  EXPECT_LE(count, ", to, ");\n");
}

// The file as the slice's commits see it.
std::string FooTest(int expected) {
  return absl::StrCat("TEST_F(FooTest, Works) {\n  EXPECT_LE(count, ", expected,
                      ");\n}\n");
}

// The slice of two commits that touch dcfs/foo_test.cc: the first (kFirst)
// has the diff `first_diff`, the last `last_diff`; `base`, `middle` and `tip`
// are the file at the base (empty: absent), after the first and after the
// last.
ScriptedRunner TwoCommitsOfFoo(std::string first_diff, std::string last_diff,
                               std::string base, std::string middle) {
  ScriptedRunner r = TwoCommits(std::move(last_diff), "1.1: change it\n");
  r.answers[ShowBase(kFooFile)] =
      base.empty()
          ? Exit(kFatal, absl::StrCat("fatal: path '", kFooFile,
                                      "' does not exist in '", kFirst, "^'\n"))
          : Exit(0, std::move(base));
  r.answers[absl::StrCat("git show ", kFirst, ":", kFooFile)] = Exit(0, middle);
  r.answers[ShowFile(true, kFooFile)] = Exit(0, std::move(middle));
  r.answers[absl::StrCat(kDiffTreePrefix, kFirst)] =
      Exit(0, std::move(first_diff));
  return r;
}

// The first commit adds FooTest.Works to a file the base lacks.
constexpr char kAddsFoo[] =
    "diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
    "new file mode 100644\n"
    "index 0000000..1234567\n"
    "--- /dev/null\n"
    "+++ b/dcfs/foo_test.cc\n"
    "@@ -0,0 +1,3 @@\n"
    "+TEST_F(FooTest, Works) {\n"
    "+  EXPECT_LE(count, 42);\n"
    "+}\n";

// A test case the slice adds has nothing to weaken: changing its expected
// value in a later commit of the slice is no finding.
TEST(Weakens, ACaseTheSliceAddsAndChangesIsNoFinding) {
  ScriptedRunner runner = TwoCommitsOfFoo(
      kAddsFoo, ChangeExpect(kExpectLine, kBaseValue, kNextValue), "",
      FooTest(kBaseValue));

  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));

  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(report.commits, IsEmpty());
}

// Nor is deleting a case the slice itself added.
TEST(Weakens, ACaseTheSliceAddsAndDeletesIsNoFinding) {
  ScriptedRunner runner =
      TwoCommitsOfFoo(kAddsFoo,
                      "diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
                      "deleted file mode 100644\n"
                      "index 1234567..0000000\n"
                      "--- a/dcfs/foo_test.cc\n"
                      "+++ /dev/null\n"
                      "@@ -1,3 +0,0 @@\n"
                      "-TEST_F(FooTest, Works) {\n"
                      "-  EXPECT_LE(count, 42);\n"
                      "-}\n",
                      "", FooTest(kBaseValue));

  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));

  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(report.commits, IsEmpty());
}

// A case the base has is judged in every commit of the slice: the later
// commit changes the expected value the first one already changed.
TEST(Weakens, ACaseTheBaseHasIsJudgedInEveryCommit) {
  ScriptedRunner runner =
      TwoCommitsOfFoo(ChangeExpect(kExpectLine, kBaseValue, kNextValue),
                      ChangeExpect(kExpectLine, kNextValue, kLastValue),
                      FooTest(kBaseValue), FooTest(kNextValue));

  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));

  EXPECT_FALSE(report.Accepted());
  ASSERT_EQ(report.commits.size(), kRangeCommits);
  EXPECT_EQ(report.commits[0].id, kFirst);
  EXPECT_EQ(report.commits[1].id, kLast);
  ASSERT_EQ(report.commits[1].findings.size(), 1);
  EXPECT_EQ(report.commits[1].findings[0].kind,
            WeakensFindingKind::kChangedValue);
  EXPECT_EQ(report.commits[1].findings[0].line, kExpectLine);
}

// A case the base has that the slice deletes is a finding, however the
// slice's other commits touch the file.
TEST(Weakens, ACaseTheBaseHasAndTheSliceDeletesIsAFinding) {
  ScriptedRunner runner = TwoCommitsOfFoo(
      ChangeExpect(kExpectLine, kBaseValue, kNextValue), kDeletedFileDiff,
      FooTest(kBaseValue), FooTest(kNextValue));

  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));

  ASSERT_EQ(report.commits.size(), kRangeCommits);
  EXPECT_EQ(report.commits[1].findings[0].kind,
            WeakensFindingKind::kDeletedTest);
}

// A changed value outside every case body belongs to no case: a helper after
// a case the slice adds does not take that case's name.
TEST(Weakens, AChangedHelperAfterACaseTheSliceAddsIsAFinding) {
  std::string base =
      "TEST_F(FooTest, Old) {\n  EXPECT_EQ(1, 1);\n}\n"
      "const char *kWant[] = {\n    \"alpha\",\n};\n";
  std::string middle =
      "TEST_F(FooTest, Old) {\n  EXPECT_EQ(1, 1);\n}\n"
      "TEST_F(FooTest, New) {\n  EXPECT_EQ(1, 1);\n}\n"
      "const char *kWant[] = {\n    \"alpha\",\n};\n";
  ScriptedRunner runner = TwoCommitsOfFoo(
      "diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
      "index 1234567..89abcde\n"
      "--- a/dcfs/foo_test.cc\n"
      "+++ b/dcfs/foo_test.cc\n"
      "@@ -3,0 +4,3 @@\n"
      "+TEST_F(FooTest, New) {\n"
      "+  EXPECT_EQ(1, 1);\n"
      "+}\n",
      "diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
      "index 1234567..89abcde\n"
      "--- a/dcfs/foo_test.cc\n"
      "+++ b/dcfs/foo_test.cc\n"
      "@@ -8,1 +8,1 @@\n"
      "-    \"alpha\",\n"
      "+    \"beta\",\n",
      base, middle);

  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));

  EXPECT_FALSE(report.Accepted());
  ASSERT_EQ(report.commits.size(), 1);
  EXPECT_EQ(report.commits[0].findings[0].kind,
            WeakensFindingKind::kChangedValue);
}

// The body of a Python case is its more indented lines, and a C++ case's
// braces are counted outside string and char literals, to the end of the file
// when they never close: a changed value in either is about the case.
TEST(Weakens, ACaseTheSliceAddsIsFoundByItsBodyInPythonAndCpp) {
  constexpr char kPy[] = "tools/foo_test.py";
  ScriptedRunner py = TwoCommits(
      "diff --git a/tools/foo_test.py b/tools/foo_test.py\n"
      "index 1234567..89abcde\n"
      "--- a/tools/foo_test.py\n"
      "+++ b/tools/foo_test.py\n"
      "@@ -3,1 +3,1 @@\n"
      "-    self.assertLessEqual(a, 1)\n"
      "+    self.assertLessEqual(a, 2)\n",
      "1.1: change it\n");
  py.answers[ShowFile(true, kPy)] = Exit(
      0,
      "import x\ndef test_x(self):\n    self.assertLessEqual(a, 1)\n\nx = 1\n");
  py.answers[ShowBase(kPy)] = Exit(0, "import x\n");
  py.answers[absl::StrCat("git show ", kFirst, ":", kPy)] =
      Exit(0, "import x\n");
  py.answers[absl::StrCat(kDiffTreePrefix, kFirst)] = Exit(0, "");
  ASSERT_OK_AND_ASSIGN(WeakensReport py_report,
                       CheckWeakens(py, MakeOptions()));
  EXPECT_THAT(py_report.commits, IsEmpty());

  ScriptedRunner cpp =
      TwoCommitsOfFoo("",
                      "diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
                      "index 1234567..89abcde\n"
                      "--- a/dcfs/foo_test.cc\n"
                      "+++ b/dcfs/foo_test.cc\n"
                      "@@ -2,1 +2,1 @@\n"
                      "-  EXPECT_LE(s, \"}\\\"{\") && c == '}';\n"
                      "+  EXPECT_LE(s, \"}\\\"{9\") && c == '}';\n",
                      "",
                      "TEST_F(FooTest, Works) {\n"
                      "  EXPECT_LE(s, \"}\\\"{\") && c == '}';\n");
  ASSERT_OK_AND_ASSIGN(WeakensReport cpp_report,
                       CheckWeakens(cpp, MakeOptions()));
  EXPECT_THAT(cpp_report.commits, IsEmpty());
}

// A case whose brace is on the next line owns its body, and a value changed
// above the first case belongs to none.
TEST(Weakens, AChangedTableAboveACaseIsAFindingWhateverTheBraceStyle) {
  std::string text =
      "const char *kWant[] = {\n    \"alpha\",\n};\n"
      "TEST_F(FooTest, Works)\n{\n  EXPECT_EQ(1, 1);\n}\n";
  ScriptedRunner runner =
      TwoCommitsOfFoo("",
                      "diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
                      "index 1234567..89abcde\n"
                      "--- a/dcfs/foo_test.cc\n"
                      "+++ b/dcfs/foo_test.cc\n"
                      "@@ -2,1 +2,1 @@\n"
                      "-    \"alpha\",\n"
                      "+    \"beta\",\n",
                      text, text);

  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));

  EXPECT_FALSE(report.Accepted());
}

// The base of the slice has to be readable to judge a finding against it.
TEST(Weakens, AnUnreadableBaseFileIsAnError) {
  ScriptedRunner runner =
      TwoCommitsOfFoo("", ChangeExpect(kExpectLine, kBaseValue, kNextValue),
                      FooTest(kBaseValue), FooTest(kBaseValue));
  runner.answers[ShowBase(kFooFile)] = Exit(1, "boom");

  EXPECT_THAT(CheckWeakens(runner, MakeOptions()),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("boom")));
}

// Each finding of a file is judged against the one reading of it at the base.
TEST(Weakens, SeveralChangesOfACaseTheBaseHasAreAllFindings) {
  ScriptedRunner runner =
      TwoCommitsOfFoo("",
                      "diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
                      "index 1234567..89abcde\n"
                      "--- a/dcfs/foo_test.cc\n"
                      "+++ b/dcfs/foo_test.cc\n"
                      "@@ -2,1 +2,1 @@\n"
                      "-  EXPECT_LE(count, 42);\n"
                      "+  EXPECT_LE(count, 43);\n"
                      "@@ -4,1 +4,1 @@\n"
                      "-  EXPECT_LE(size, 1);\n"
                      "+  EXPECT_LE(size, 2);\n",
                      "TEST_F(FooTest, Works) {\n  EXPECT_LE(count, 42);\n\n"
                      "  EXPECT_LE(size, 1);\n}\n",
                      "TEST_F(FooTest, Works) {\n  EXPECT_LE(count, 42);\n\n"
                      "  EXPECT_LE(size, 1);\n}\n");

  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));

  ASSERT_EQ(report.commits.size(), 1);
  EXPECT_THAT(report.commits[0].findings, SizeIs(kRangeCommits));
}

TEST(Weakens, AChangedExpectedValueIsAFinding) {
  std::string diff =
      "diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
      "index 1234567..89abcde\n"
      "--- a/dcfs/foo_test.cc\n"
      "+++ b/dcfs/foo_test.cc\n"
      "@@ -10,1 +10,1 @@\n"
      "-  EXPECT_LE(count, 42);\n"
      "+  EXPECT_LE(count, 43);\n";
  ScriptedRunner runner = TwoCommits(diff, "1.1: change the expectation\n");

  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));

  EXPECT_FALSE(report.Accepted());
  ASSERT_EQ(report.commits.size(), 1);
  ASSERT_EQ(report.commits[0].findings.size(), 1);
  const WeakensFinding &finding = report.commits[0].findings[0];
  EXPECT_EQ(finding.kind, WeakensFindingKind::kChangedValue);
  EXPECT_THAT(finding.name, IsEmpty());
  EXPECT_EQ(finding.file, "dcfs/foo_test.cc");
  EXPECT_EQ(finding.line, 10);
  EXPECT_EQ(finding.old_text, "  EXPECT_LE(count, 42);");
  EXPECT_EQ(finding.new_text, "  EXPECT_LE(count, 43);");
}

// A commit that changes a Python assert method (assertEqual to
// assertNotEqual, the operator) changes an expected value.
TEST(Weakens, AChangedPythonAssertMethodIsAFinding) {
  std::string diff =
      "diff --git a/tools/foo_test.py b/tools/foo_test.py\n"
      "index 1234567..89abcde\n"
      "--- a/tools/foo_test.py\n"
      "+++ b/tools/foo_test.py\n"
      "@@ -10,1 +10,1 @@\n"
      "-    self.assertEqual(count, 42)\n"
      "+    self.assertNotEqual(count, 43)\n";
  ScriptedRunner runner = TwoCommits(diff, "1.1: flip the assertion\n");

  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));

  EXPECT_FALSE(report.Accepted());
  ASSERT_EQ(report.commits.size(), 1);
  ASSERT_EQ(report.commits[0].findings.size(), 1);
  const WeakensFinding &finding = report.commits[0].findings[0];
  EXPECT_EQ(finding.kind, WeakensFindingKind::kChangedValue);
  EXPECT_THAT(finding.name, IsEmpty());
  EXPECT_EQ(finding.file, "tools/foo_test.py");
  EXPECT_EQ(finding.line, 10);
  EXPECT_EQ(finding.old_text, "    self.assertEqual(count, 42)");
  EXPECT_EQ(finding.new_text, "    self.assertNotEqual(count, 43)");
}

// The test is removed from one file and added to another: a rename, not a
// deletion, so it is not a finding.
TEST(Weakens, AReAddedTestCaseIsNotADeletion) {
  std::string diff =
      "diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
      "index 1234567..0000000\n"
      "--- a/dcfs/foo_test.cc\n"
      "+++ /dev/null\n"
      "@@ -1,1 +0,0 @@\n"
      "-TEST_F(FooTest, Works) {\n"
      "diff --git a/dcfs/bar_test.cc b/dcfs/bar_test.cc\n"
      "new file mode 100644\n"
      "index 0000000..89abcde\n"
      "--- /dev/null\n"
      "+++ b/dcfs/bar_test.cc\n"
      "@@ -0,0 +1,1 @@\n"
      "+TEST_F(FooTest, Works) {\n";
  ScriptedRunner runner = TwoCommits(diff, "1.1: move the test\n");

  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));

  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(report.commits, IsEmpty());
}

// A commit that deletes a check function of the repo's test shell (a guest
// script's check_*, docs/style.md section 2) deletes a test case.
TEST(Weakens, ADeletedGuestScriptCheckIsAFinding) {
  std::string diff =
      "diff --git a/test/qemu/guest/write.sh b/test/qemu/guest/write.sh\n"
      "index 1234567..89abcde\n"
      "--- a/test/qemu/guest/write.sh\n"
      "+++ b/test/qemu/guest/write.sh\n"
      "@@ -102,1 +101,0 @@\n"
      "-check_cold() {\n";
  ScriptedRunner runner = TwoCommits(diff, "1.1: drop the cold check\n");

  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));

  EXPECT_FALSE(report.Accepted());
  ASSERT_EQ(report.commits.size(), 1);
  ASSERT_EQ(report.commits[0].findings.size(), 1);
  const WeakensFinding &finding = report.commits[0].findings[0];
  EXPECT_EQ(finding.kind, WeakensFindingKind::kDeletedTest);
  EXPECT_EQ(finding.name, "check_cold");
  EXPECT_EQ(finding.file, "test/qemu/guest/write.sh");
  EXPECT_EQ(finding.line, 102);
  EXPECT_EQ(finding.old_text, "check_cold() {");
  EXPECT_THAT(finding.new_text, IsEmpty());
}

// A commit that removes a test macro call from a BUILD file deletes a test
// case, named by the call's name attribute.
TEST(Weakens, ARemovedStarlarkTestCallIsAFinding) {
  std::string diff =
      "diff --git a/tools/BUILD.bazel b/tools/BUILD.bazel\n"
      "index 1234567..89abcde\n"
      "--- a/tools/BUILD.bazel\n"
      "+++ b/tools/BUILD.bazel\n"
      "@@ -10,5 +9,0 @@\n"
      "-qemu_cc_test(\n"
      "-    name = \"foo_test\",\n"
      "-    srcs = [\"foo_test.cc\"],\n"
      "-)\n";
  ScriptedRunner runner = TwoCommits(diff, "1.1: drop the foo test\n");

  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));

  EXPECT_FALSE(report.Accepted());
  ASSERT_EQ(report.commits.size(), 1);
  ASSERT_EQ(report.commits[0].findings.size(), 1);
  const WeakensFinding &finding = report.commits[0].findings[0];
  EXPECT_EQ(finding.kind, WeakensFindingKind::kDeletedTest);
  EXPECT_EQ(finding.name, "foo_test");
  EXPECT_EQ(finding.file, "tools/BUILD.bazel");
}

TEST(Weakens, AWeakensTrailerWithAReasonAccepts) {
  std::string message =
      "1.1: delete the test\n"
      "\n"
      "The test exercised a syscall the step removes.\n"
      "\n"
      "Weakens: the syscall it exercised is gone\n"
      "Co-Authored-By: Claude Sonnet 5.5 <noreply@anthropic.com>\n";
  ScriptedRunner runner = TwoCommits(kDeletedFileDiff, message);

  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));

  EXPECT_TRUE(report.Accepted());
  ASSERT_EQ(report.commits.size(), 1);
  EXPECT_EQ(report.commits[0].waiver, "the syscall it exercised is gone");
  EXPECT_FALSE(report.commits[0].misplaced_waiver);
  EXPECT_THAT(FormatWeakensReport(report), Not(HasSubstr("not read")));
}

// A `Weakens:` line above the last paragraph is not a trailer: the range is
// refused, and the report says the line was seen and why it was not read.
TEST(Weakens, AWeakensLineOutsideTheLastParagraphIsNamedAsNotRead) {
  std::string message =
      "1.1: delete the test\n"
      "\n"
      "Weakens: the syscall it exercised is gone\n"
      "\n"
      "Co-Authored-By: Claude Sonnet 5.5 <noreply@anthropic.com>\n";
  ScriptedRunner runner = TwoCommits(kDeletedFileDiff, message);

  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));

  EXPECT_FALSE(report.Accepted());
  ASSERT_EQ(report.commits.size(), 1);
  EXPECT_TRUE(report.commits[0].misplaced_waiver);
  std::string text = FormatWeakensReport(report);
  EXPECT_THAT(text, HasSubstr("has a `Weakens:` line that is not read"));
  EXPECT_THAT(text, HasSubstr("`Weakens: none: WHY`"));
  EXPECT_THAT(text, HasSubstr("russ for a test under dcfs/"));
}

// The gate judges a range as one (russ, 2026-12-12: "A full stack should be
// tests-first, not each commit"): the reason may sit on any commit of the
// range, but it covers another commit's findings only where it names their
// file or test.
std::string FirstMessage(std::string_view reason) {
  return absl::StrCat("1.0: review fixes\n\nWeakens: ", reason, "\n");
}

// The report of the range whose first commit says `reason`, and whose last
// commit deletes FooTest.Works of dcfs/foo_test.cc and says nothing.
WeakensReport RangeWithReason(std::string_view reason,
                              std::string_view diff = kDeletedFileDiff,
                              std::string_view tree = "") {
  ScriptedRunner runner = TwoCommits(std::string(diff), "1.1: delete it\n");
  runner.answers[absl::StrCat("git ls-tree -r --name-only ", kLast)] =
      Exit(0, std::string(tree));
  runner.answers[std::string("git log -1 --format=%B ") + kFirst] =
      Exit(0, FirstMessage(reason));
  absl::StatusOr<WeakensReport> report = CheckWeakens(runner, MakeOptions());
  EXPECT_THAT(report, IsOk());
  return *std::move(report);
}

TEST(Weakens, AReasonOfAnotherCommitThatNamesTheFileByPathWaivesAndSaysSo) {
  WeakensReport report =
      RangeWithReason("dcfs/foo_test.cc is replaced by bar_test.cc");
  EXPECT_TRUE(report.Accepted());
  ASSERT_EQ(report.commits.size(), 1);
  EXPECT_EQ(report.commits[0].waiver, std::nullopt);
  EXPECT_THAT(FormatWeakensReport(report),
              HasSubstr("waived by " + std::string(kFirst).substr(0, 12) +
                        "'s reason that names dcfs/foo_test.cc"));
}

TEST(Weakens, AReasonThatNamesTheFileByBaseNameWaives) {
  EXPECT_TRUE(RangeWithReason("foo_test.cc is replaced").Accepted());
  EXPECT_TRUE(RangeWithReason("see (foo_test.cc).").Accepted());
}

TEST(Weakens, AReasonThatNamesTheWholeTestWaives) {
  EXPECT_TRUE(RangeWithReason("FooTest.Works is replaced").Accepted());
  EXPECT_TRUE(RangeWithReason("(FooTest.Works)").Accepted());
}

// The case or the function alone (Works, Write, Open) is an ordinary word.
TEST(Weakens, TheCaseAloneIsAnOrdinaryWordAndNamesNothing) {
  EXPECT_FALSE(RangeWithReason("the Works case is replaced").Accepted());
  EXPECT_FALSE(RangeWithReason("the FooTest suite is gone: Works").Accepted());
  std::string diff = absl::StrReplaceAll(
      kDeletedFileDiff, {{"FooTest, Works", "WaitcountTest, Write"}});
  EXPECT_FALSE(RangeWithReason("Write the file again", diff).Accepted());
  EXPECT_TRUE(
      RangeWithReason("WaitcountTest.Write is replaced", diff).Accepted());
}

// A base name counts when no `/` stands before it: a reason about
// tools/foo_test.cc is not one about dcfs/foo_test.cc.
TEST(Weakens, ABaseNameAfterAnotherDirectoryNamesNothing) {
  EXPECT_FALSE(RangeWithReason("tools/foo_test.cc is replaced").Accepted());
  EXPECT_TRUE(RangeWithReason("dcfs/foo_test.cc is replaced").Accepted());
  EXPECT_TRUE(RangeWithReason("foo_test.cc is replaced").Accepted());
}

// A base name that several files of the tree have names none of them.
TEST(Weakens, ABaseNameTwoFilesShareNamesNeither) {
  EXPECT_FALSE(RangeWithReason("foo_test.cc is replaced", kDeletedFileDiff,
                               "tools/foo_test.cc\ndcfs/bar.cc\n")
                   .Accepted());
  EXPECT_TRUE(RangeWithReason("dcfs/foo_test.cc is replaced", kDeletedFileDiff,
                              "tools/foo_test.cc\n")
                  .Accepted());
  // Another base name of the tree changes nothing.
  EXPECT_TRUE(RangeWithReason("foo_test.cc is replaced", kDeletedFileDiff,
                              "tools/bar_test.cc\n")
                  .Accepted());
}

constexpr char kDeletedTargetDiff[] =
    "diff --git a/tools/BUILD.bazel b/tools/BUILD.bazel\n"
    "index 1234567..89abcde\n"
    "--- a/tools/BUILD.bazel\n"
    "+++ b/tools/BUILD.bazel\n"
    "@@ -10,5 +9,0 @@\n"
    "-qemu_cc_test(\n"
    "-    name = \"foo_test\",\n"
    "-    srcs = [\"foo_test.cc\"],\n"
    "-)\n";

// The path or the base name is the whole reason, or has a word character on
// one side: only a whole word names.
TEST(Weakens, APathAloneIsAReasonAndOneInsideAWordIsNot) {
  EXPECT_TRUE(RangeWithReason("dcfs/foo_test.cc").Accepted());
  EXPECT_TRUE(RangeWithReason("foo_test.cc").Accepted());
  EXPECT_FALSE(RangeWithReason("Xdcfs/foo_test.cc").Accepted());
  EXPECT_FALSE(RangeWithReason("dcfs/foo_test.cc2").Accepted());
  EXPECT_FALSE(RangeWithReason("Xfoo_test.cc").Accepted());
  // Its own path in the tree is no other file.
  EXPECT_TRUE(
      RangeWithReason("foo_test.cc", kDeletedFileDiff, "dcfs/foo_test.cc\n")
          .Accepted());
}

TEST(Weakens, ATreeThatCannotBeListedIsAnError) {
  ScriptedRunner runner = TwoCommits(kDeletedFileDiff, "1.1: delete it\n");
  runner.answers[std::string("git log -1 --format=%B ") + kFirst] =
      Exit(0, FirstMessage("something"));
  runner.answers[absl::StrCat("git ls-tree -r --name-only ", kLast)] =
      Exit(kFatal, "fatal: bad tree\n");
  EXPECT_THAT(CheckWeakens(runner, MakeOptions()),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("bad tree")));
}

TEST(Weakens, ABuildFileIsNamedByPathAndATargetByItsName) {
  constexpr char kTree[] = "tools/BUILD.bazel\ndcfs/BUILD.bazel\n";
  EXPECT_FALSE(
      RangeWithReason("dcfs/BUILD.bazel is changed", kDeletedTargetDiff, kTree)
          .Accepted());
  EXPECT_FALSE(
      RangeWithReason("BUILD.bazel is changed", kDeletedTargetDiff, kTree)
          .Accepted());
  EXPECT_TRUE(
      RangeWithReason("tools/BUILD.bazel is changed", kDeletedTargetDiff, kTree)
          .Accepted());
  EXPECT_TRUE(
      RangeWithReason("the foo_test target is gone", kDeletedTargetDiff, kTree)
          .Accepted());
}

// The gate asks each test target that ran at BASE and not at TIP by its label
// (//PACKAGE:NAME) in a `Weakens:` line: a finding of a deleted target shows
// the label and the line to add has it, a reason that names it waives, and
// one that waives without it is warned about, or refused when the rule is a
// native one the diff shows whole.
constexpr char kDeletedNativeDiff[] =
    "diff --git a/tools/BUILD.bazel b/tools/BUILD.bazel\n"
    "index 1234567..89abcde\n"
    "--- a/tools/BUILD.bazel\n"
    "+++ b/tools/BUILD.bazel\n"
    "@@ -10,5 +9,0 @@\n"
    "-cc_test(\n"
    "-    name = \"foo_test\",\n"
    "-    srcs = [\"foo_test.cc\"],\n"
    "-)\n";

// The range whose last commit deletes a target and says `own`, whose first
// says `first`, and whose last commit's tools/BUILD.bazel is `at_tip`.
WeakensReport LabelRange(std::string_view diff, std::string_view own,
                         std::string_view first = "1.0: base\n",
                         std::string_view at_tip = "") {
  ScriptedRunner runner = TwoCommits(
      std::string(diff), absl::StrCat("1.1: delete it\n\n", own, "\n"));
  runner.answers[std::string("git log -1 --format=%B ") + kFirst] =
      Exit(0, std::string(first));
  runner.answers[ShowFile(false, "tools/BUILD.bazel")] =
      Exit(0, std::string(at_tip));
  absl::StatusOr<WeakensReport> report = CheckWeakens(runner, MakeOptions());
  EXPECT_THAT(report, IsOk());
  return *std::move(report);
}

TEST(Weakens, ADeletedTargetShowsItsLabelAndTheLineToAddNamesIt) {
  WeakensReport report = LabelRange(kDeletedTargetDiff, "Weakens: none");
  ASSERT_EQ(report.commits.size(), 1);
  EXPECT_EQ(report.commits[0].findings[0].label, "//tools:foo_test");
  std::string text = FormatWeakensReport(report);
  EXPECT_THAT(text, HasSubstr("deleted test case: foo_test at tools/BUILD."
                              "bazel:10 (//tools:foo_test)"));
  EXPECT_THAT(text,
              HasSubstr("    Weakens: tools/BUILD.bazel //tools:foo_test: "
                        "WHY\n"));
}

TEST(Weakens, AReasonThatNamesTheLabelNamesTheTest) {
  WeakensReport report =
      LabelRange(kDeletedTargetDiff, "Weakens: //tools:foo_test is retired");
  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(FormatWeakensReport(report), Not(HasSubstr("warning")));
  // Another commit's reason that names only the label waives too.
  WeakensReport other =
      LabelRange(kDeletedTargetDiff, "Weakens: none",
                 "1.0: base\n\nWeakens: //tools:foo_test is retired\n");
  EXPECT_TRUE(other.Accepted());
}

// A macro may add suffixes (_uml, _ext4, _test_uml) or build the name in a
// comprehension, so what the gate asks for is not known at commit time: a
// warning, and the reason waives as it does.
TEST(Weakens, AReasonWithoutTheLabelWaivesAMacroTargetWithAWarning) {
  WeakensReport report =
      LabelRange(kDeletedTargetDiff, "Weakens: the test moved");
  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(FormatWeakensReport(report),
              HasSubstr("warning: the gate will ask for //tools:foo_test"));
}

// A native test rule with a literal name at the top of the file is the
// target the gate lists: refused at once, with the label to name.
TEST(Weakens, AReasonWithoutTheLabelRefusesANativeRuleAtOnce) {
  WeakensReport report =
      LabelRange(kDeletedNativeDiff, "Weakens: the test moved");
  EXPECT_FALSE(report.Accepted());
  std::string text = FormatWeakensReport(report);
  EXPECT_THAT(text, HasSubstr("the gate will ask for //tools:foo_test"));
  EXPECT_THAT(text, HasSubstr("Weakens: tools/BUILD.bazel //tools:foo_test: "
                              "WHY"));
  // Naming the label, on this commit or another, accepts it.
  EXPECT_TRUE(LabelRange(kDeletedNativeDiff, "Weakens: //tools:foo_test moved")
                  .Accepted());
  EXPECT_TRUE(LabelRange(kDeletedNativeDiff, "Weakens: the test moved",
                         "1.0: b\n\nWeakens: //tools:foo_test moved\n")
                  .Accepted());
}

TEST(Weakens, ATargetNamedByAFormatHasNoLabel) {
  std::string diff = absl::StrReplaceAll(
      kDeletedNativeDiff, {{"name = \"foo_test\"", "name = \"foo_%s_test\""}});
  WeakensReport report = LabelRange(diff, "Weakens: the test moved");
  EXPECT_TRUE(report.Accepted());
  EXPECT_EQ(report.commits[0].findings[0].label, "");
  EXPECT_THAT(FormatWeakensReport(report), Not(HasSubstr("warning")));
}

TEST(Weakens, ARootTargetHasTheEmptyPackage) {
  std::string diff = absl::StrReplaceAll(
      kDeletedNativeDiff, {{"tools/BUILD.bazel", "BUILD.bazel"}});
  ScriptedRunner runner = TwoCommits(diff, "1.1: delete it\n");
  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));
  EXPECT_EQ(report.commits[0].findings[0].label, "//:foo_test");
}

TEST(Weakens, ABuildFileThatCannotBeReadAtTheTipIsAnError) {
  ScriptedRunner runner = TwoCommits(
      kDeletedNativeDiff, "1.1: delete it\n\nWeakens: the test moved\n");
  runner.again[ShowFile(false, "tools/BUILD.bazel")] = Exit(1, "boom\n");
  EXPECT_THAT(CheckWeakens(runner, MakeOptions()),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("boom")));
}

TEST(Weakens, ARuleInsideACallOrOneStillAtTheTipIsOnlyWarnedAbout) {
  std::string comprehension =
      absl::StrReplaceAll(kDeletedNativeDiff, {{"-cc_test(", "-    cc_test("}});
  WeakensReport warned = LabelRange(comprehension, "Weakens: the test moved");
  EXPECT_TRUE(warned.Accepted());
  EXPECT_THAT(FormatWeakensReport(warned), HasSubstr("warning"));
  // The target is still in the file at the last commit: the gate loses
  // nothing, so it asks nothing.
  WeakensReport kept =
      LabelRange(kDeletedNativeDiff, "Weakens: the test moved", "1.0: base\n",
                 "cc_test(\n    name = \"foo_test\",\n)\n");
  EXPECT_TRUE(kept.Accepted());
  EXPECT_THAT(FormatWeakensReport(kept), Not(HasSubstr("warning")));
}

TEST(Weakens, ATargetNameOfOneWordOrAMacrosNameNamesNothing) {
  std::string one_word = absl::StrReplaceAll(
      kDeletedTargetDiff, {{"name = \"foo_test\"", "name = \"lib\""}});
  EXPECT_FALSE(RangeWithReason("lib is retired", one_word).Accepted());
  // A call with no name is judged by its macro, which is no name.
  std::string macro = absl::StrReplaceAll(
      kDeletedTargetDiff, {{"-    name = \"foo_test\",\n", ""}});
  EXPECT_FALSE(
      RangeWithReason("qemu_cc_test targets are retired", macro).Accepted());
}

TEST(Weakens, ABaseNameThatIsOnlyPartOfALongerWordNamesNothing) {
  EXPECT_FALSE(RangeWithReason("my_foo_test.cc is replaced").Accepted());
  EXPECT_FALSE(RangeWithReason("foo_test.cc2 is replaced").Accepted());
  EXPECT_FALSE(RangeWithReason("the NetworksFoo case").Accepted());
}

TEST(Weakens, AnUnrelatedReasonOnAnotherCommitWaivesNothing) {
  WeakensReport report = RangeWithReason("the syscall it exercised is gone");
  EXPECT_FALSE(report.Accepted());
  ASSERT_EQ(report.commits.size(), 1);
  std::string text = FormatWeakensReport(report);
  EXPECT_THAT(text, HasSubstr("dcfs/foo_test.cc"));
  EXPECT_THAT(text, HasSubstr("not waived"));
  // The line to add, and what it must name.
  EXPECT_THAT(text, HasSubstr("`Weakens: REASON`"));
  EXPECT_THAT(text, HasSubstr("names the file or the test"));
}

TEST(Weakens, AnOwnReasonCoversTheOwnFindingsWhateverItSays) {
  ScriptedRunner runner =
      TwoCommits(kDeletedFileDiff, "1.1: delete it\n\nWeakens: gone\n");
  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));
  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(FormatWeakensReport(report),
              HasSubstr("waived by this commit's reason"));
}

// `Weakens: none` followed by nothing or by punctuation only is a claim that
// nothing is weakened, not a reason: harmless with no findings, a refusal with
// findings.
TEST(Weakens, ABareNoneWaivesNothingAndTheRefusalSaysTheClaimIsWrong) {
  for (std::string_view claim :
       {"none", "None", "NONE", "none.", "none;", "none -", "none:", "none -- ",
        "none \xe2\x80\x94", "none \xe2\x80\x93", "none, ."}) {
    ScriptedRunner runner =
        TwoCommits(kDeletedFileDiff,
                   absl::StrCat("1.1: delete it\n\nWeakens: ", claim, "\n"));
    ASSERT_OK_AND_ASSIGN(WeakensReport report,
                         CheckWeakens(runner, MakeOptions()));
    EXPECT_FALSE(report.Accepted()) << claim;
    std::string text = FormatWeakensReport(report);
    EXPECT_THAT(text, HasSubstr("claims nothing is weakened")) << claim;
    EXPECT_THAT(text, HasSubstr("`Weakens: none: WHY`")) << claim;
    EXPECT_THAT(text, HasSubstr("deleted test case: FooTest.Works")) << claim;
  }
}

TEST(Weakens, ABareNoneWithNoFindingIsHarmless) {
  std::string diff =
      "diff --git a/docs/plan/note.md b/docs/plan/note.md\n"
      "--- a/docs/plan/note.md\n+++ b/docs/plan/note.md\n"
      "@@ -1,1 +1,1 @@\n-old text\n+new text\n";
  ScriptedRunner runner = TwoCommits(diff, "1.1: edit it\n\nWeakens: none\n");
  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));
  EXPECT_TRUE(report.Accepted());
}

TEST(Weakens, NoneWithAReasonIsTheFormForAFindingThatIsNoWeakening) {
  for (std::string_view line :
       {"none: the case moved to bar_test.cc", "none; the case moved",
        "None: why", "none - the case moved", "nonexistent syscall"}) {
    ScriptedRunner runner =
        TwoCommits(kDeletedFileDiff,
                   absl::StrCat("1.1: delete it\n\nWeakens: ", line, "\n"));
    ASSERT_OK_AND_ASSIGN(WeakensReport report,
                         CheckWeakens(runner, MakeOptions()));
    EXPECT_TRUE(report.Accepted()) << line;
  }
}

TEST(Weakens,
     ABareNoneBesideAReasonAboutSomethingElseOnAnotherCommitIsRefused) {
  ScriptedRunner runner =
      TwoCommits(kDeletedFileDiff, "1.1: delete it\n\nWeakens: none\n");
  runner.answers[std::string("git log -1 --format=%B ") + kFirst] =
      Exit(0, FirstMessage("the syscall it exercised is gone"));
  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(FormatWeakensReport(report), HasSubstr("claims nothing"));
}

TEST(Weakens, ABareNoneBesideAReasonThatNamesTheFileIsCovered) {
  ScriptedRunner runner =
      TwoCommits(kDeletedFileDiff, "1.1: delete it\n\nWeakens: none\n");
  runner.answers[std::string("git log -1 --format=%B ") + kFirst] =
      Exit(0, FirstMessage("foo_test.cc is replaced"));
  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));
  EXPECT_TRUE(report.Accepted());
}

// The line the refusal prints for a file, with the file and the test filled
// in: the shortest honest way is to copy it and say why.
TEST(Weakens, TheRefusalPrintsTheLineToAddAndWithAReasonItWaives) {
  ScriptedRunner refused = TwoCommits(kDeletedFileDiff, "1.1: delete it\n");
  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(refused, MakeOptions()));
  ASSERT_FALSE(report.Accepted());
  std::string text = FormatWeakensReport(report);
  EXPECT_THAT(text,
              HasSubstr("Weakens: dcfs/foo_test.cc FooTest.Works: WHY\n"));
  size_t at = text.find("Weakens: dcfs/foo_test.cc");
  std::string line = text.substr(at, text.find('\n', at) - at);
  // On the commit itself, and on another commit of the range.
  std::string reason_line = absl::StrReplaceAll(line, {{"WHY", "it moved"}});
  ScriptedRunner own = TwoCommits(
      kDeletedFileDiff, absl::StrCat("1.1: delete it\n\n", reason_line, "\n"));
  ASSERT_OK_AND_ASSIGN(WeakensReport own_report,
                       CheckWeakens(own, MakeOptions()));
  EXPECT_TRUE(own_report.Accepted());
  EXPECT_TRUE(
      RangeWithReason(reason_line.substr(sizeof("Weakens: ") - 1)).Accepted());
}

TEST(Weakens, ALineLeftWithTheLiteralWhyOrReasonIsNoReason) {
  for (std::string_view line :
       {"dcfs/foo_test.cc FooTest.Works: WHY", "none: WHY", "WHY", "REASON",
        "dcfs/foo_test.cc: WHY."}) {
    ScriptedRunner runner =
        TwoCommits(kDeletedFileDiff,
                   absl::StrCat("1.1: delete it\n\nWeakens: ", line, "\n"));
    ASSERT_OK_AND_ASSIGN(WeakensReport report,
                         CheckWeakens(runner, MakeOptions()));
    EXPECT_FALSE(report.Accepted()) << line;
    EXPECT_THAT(FormatWeakensReport(report), HasSubstr("still says WHY"))
        << line;
  }
  EXPECT_FALSE(RangeWithReason("dcfs/foo_test.cc: WHY").Accepted());
}

TEST(Weakens, TheLineToAddIsPrintedOncePerUncoveredFile) {
  std::string diff = std::string(kDeletedFileDiff) +
                     "diff --git a/dcfs/bar_test.cc b/dcfs/bar_test.cc\n"
                     "deleted file mode 100644\n"
                     "index 1234567..0000000\n"
                     "--- a/dcfs/bar_test.cc\n"
                     "+++ /dev/null\n"
                     "@@ -1,3 +0,0 @@\n"
                     "-TEST_F(BarTest, Holds) {\n"
                     "-  EXPECT_EQ(a, 1);\n"
                     "-}\n";
  ScriptedRunner runner = TwoCommits(diff, "1.1: delete both\n");
  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));
  std::string text = FormatWeakensReport(report);
  EXPECT_THAT(text, HasSubstr("Weakens: dcfs/foo_test.cc FooTest.Works: WHY"));
  EXPECT_THAT(text, HasSubstr("Weakens: dcfs/bar_test.cc BarTest.Holds: WHY"));
  // A reason that names one file leaves the other in the refusal.
  ScriptedRunner partly = TwoCommits(diff, "1.1: delete both\n");
  partly.answers[std::string("git log -1 --format=%B ") + kFirst] =
      Exit(0, FirstMessage("foo_test.cc moved"));
  ASSERT_OK_AND_ASSIGN(WeakensReport rest, CheckWeakens(partly, MakeOptions()));
  EXPECT_FALSE(rest.Accepted());
  std::string rest_text = FormatWeakensReport(rest);
  EXPECT_THAT(rest_text, HasSubstr("Weakens: dcfs/bar_test.cc BarTest.Holds"));
  EXPECT_THAT(rest_text,
              Not(HasSubstr("Weakens: dcfs/foo_test.cc FooTest.Works: WHY")));
}

// A line over the width of a message is printed wrapped, and the wrapped line
// is read whole.
TEST(Weakens, ALongLineToAddIsWrappedAndStillWaivesWithAReason) {
  std::string diff = absl::StrReplaceAll(
      kDeletedFileDiff,
      {{"dcfs/foo_test.cc", "dcfs/a_rather_long_name_of_a_test_file_test.cc"},
       {"FooTest, Works", "ALongSuiteName, AndALongCaseNameToo"}});
  ScriptedRunner runner = TwoCommits(diff, "1.1: delete it\n");
  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));
  std::string text = FormatWeakensReport(report);
  EXPECT_THAT(text,
              HasSubstr("    Weakens: dcfs/a_rather_long_name_of_a_test_file_"
                        "test.cc\n      ALongSuiteName.AndALongCaseNameToo: "
                        "WHY\n"));
  ScriptedRunner wrapped = TwoCommits(
      diff,
      "1.1: delete it\n\nWeakens: dcfs/a_rather_long_name_of_a_test_file_test"
      ".cc\n  ALongSuiteName.AndALongCaseNameToo: it moved\n");
  ASSERT_OK_AND_ASSIGN(WeakensReport waived,
                       CheckWeakens(wrapped, MakeOptions()));
  EXPECT_TRUE(waived.Accepted());
}

// The line to add names the test of each kind of finding that has one, and
// only the commits that are not waived are listed.
TEST(Weakens, TheLineToAddNamesTheTestOfEachKindOfFinding) {
  constexpr size_t kLongName = 80;
  WeakensReport report{.first = kFirst, .last = kLast};
  report.commits.push_back(
      {.id = kFirst,
       .findings = {{.kind = WeakensFindingKind::kDeletedTest,
                     .name = "Waived.Case",
                     .file = "w_test.cc"}},
       .waiver = "a reason"});
  std::string long_list = absl::StrCat(std::string(kLongName, 'x'), ".txt");
  report.commits.push_back(
      {.id = kLast,
       .findings = {
           {.kind = WeakensFindingKind::kRemovedAssertion,
            .name = "Suite.Case",
            .file = "a_test.cc"},
           {.kind = WeakensFindingKind::kChangedValue,
            .file = "b_test.cc",
            .test_case = "Other.Case"},
           {.kind = WeakensFindingKind::kChangedValue, .file = "c_test.cc"},
           {.kind = WeakensFindingKind::kLoosened,
            .name = "entry",
            .file = long_list}}});
  std::string text = FormatWeakensReport(report);
  EXPECT_THAT(text, HasSubstr("    Weakens: a_test.cc Suite.Case: WHY\n"));
  EXPECT_THAT(text, HasSubstr("    Weakens: b_test.cc Other.Case: WHY\n"));
  EXPECT_THAT(text, HasSubstr("    Weakens: c_test.cc: WHY\n"));
  // No test to name, so no wrapping however long the file.
  EXPECT_THAT(text,
              HasSubstr(absl::StrCat("    Weakens: ", long_list, ": WHY\n")));
  EXPECT_THAT(text, Not(HasSubstr("Weakens: w_test.cc")));
  EXPECT_THAT(text, Not(HasSubstr("not waived, commit aaaaaaaaaaaa")));
}

TEST(Weakens, WeakensWaiverIsNoneForABareClaim) {
  EXPECT_EQ(WeakensWaiver("s\n\nWeakens: none\n"), std::nullopt);
  EXPECT_EQ(WeakensWaiver("s\n\nWeakens: none.\n"), std::nullopt);
  EXPECT_EQ(WeakensWaiver("s\n\nWeakens: none; why\n"), "none; why");
  EXPECT_EQ(WeakensWaiver("s\n\nWeakens: none\nWeakens: why\n"), "why");
  // Only punctuation after a word that is not `none` is still text.
  EXPECT_EQ(WeakensWaiver("s\n\nWeakens: ...\n"), "...");
}

TEST(Weakens, AnEmptyWeakensTrailerIsNotAWaiver) {
  std::string message = "1.1: delete the test\n\nWeakens:\n";
  ScriptedRunner runner = TwoCommits(kDeletedFileDiff, message);

  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));

  EXPECT_FALSE(report.Accepted());
  ASSERT_EQ(report.commits.size(), 1);
  EXPECT_EQ(report.commits[0].waiver, std::nullopt);
}

// A commit that touches only a docs file changes no test and no expectation.
TEST(Weakens, ADocsOnlyCommitHasNoFindings) {
  std::string diff =
      "diff --git a/docs/plan/note.md b/docs/plan/note.md\n"
      "index 1234567..89abcde\n"
      "--- a/docs/plan/note.md\n"
      "+++ b/docs/plan/note.md\n"
      "@@ -1,1 +1,1 @@\n"
      "-old text\n"
      "+new text\n";
  ScriptedRunner runner = TwoCommits(diff, "1.1: edit the note\n");

  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));

  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(report.commits, IsEmpty());
}

// A commit that rewords a string in production code (a file that is not a
// test) changes no test and no expected value: the check looks at the
// commit's test files only.
TEST(Weakens, AChangedStringInProductionCodeIsNotAFinding) {
  std::string diff =
      "diff --git a/dcfs/foo.cc b/dcfs/foo.cc\n"
      "index 1234567..89abcde\n"
      "--- a/dcfs/foo.cc\n"
      "+++ b/dcfs/foo.cc\n"
      "@@ -10,1 +10,1 @@\n"
      "-    \"old message line\"\n"
      "+    \"new message line\"\n";
  ScriptedRunner runner = TwoCommits(diff, "1.1: reword the message\n");

  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));

  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(report.commits, IsEmpty());
}

TEST(Weakens, GtestCaseFindsGtestDeclarations) {
  EXPECT_EQ(GtestCase("TEST_F(FooTest, Works) {"), "FooTest.Works");
  EXPECT_EQ(GtestCase("TEST(FooTest, Works) {"), "FooTest.Works");
  EXPECT_EQ(GtestCase("TEST_P(FooTest, Works) {"), "FooTest.Works");
  EXPECT_EQ(GtestCase("TYPED_TEST(FooTest, Works) {"), "FooTest.Works");
  EXPECT_EQ(GtestCase("  TEST_F(FooTest, Works) {"), "FooTest.Works");
  EXPECT_EQ(GtestCase("TEST_F( FooTest , Works ) {"), "FooTest.Works");
  // TYPED_TEST_SUITE declares no test case.
  EXPECT_EQ(GtestCase("TYPED_TEST_SUITE(FooTest, Types) {"), std::nullopt);
  // A comment is not a declaration.
  EXPECT_EQ(GtestCase("// TEST_F(FooTest, Works) {"), std::nullopt);
  EXPECT_EQ(GtestCase("* TEST_F(FooTest, Works) {"), std::nullopt);
  // No declaration.
  EXPECT_EQ(GtestCase("TESTS(FooTest, Works) {"), std::nullopt);
  EXPECT_EQ(GtestCase("x = 1"), std::nullopt);
}

TEST(Weakens, PythonTestFindsPythonTestFunctions) {
  EXPECT_EQ(PythonTest("def test_works(self):"), "test_works");
  EXPECT_EQ(PythonTest("  def test_works(self):"), "test_works");
  EXPECT_EQ(PythonTest("def test_works():"), "test_works");
  // Not a test (no test_ prefix).
  EXPECT_EQ(PythonTest("def helper(self):"), std::nullopt);
  // Not a def.
  EXPECT_EQ(PythonTest("x = 1"), std::nullopt);
}

TEST(Weakens, ShellTestFindsShellTestFunctions) {
  EXPECT_EQ(ShellTest("test_foo() {"), "test_foo");
  EXPECT_EQ(ShellTest("function test_foo() {"), "test_foo");
  EXPECT_EQ(ShellTest("function test_foo {"), "test_foo");
  EXPECT_EQ(ShellTest("foo_test() {"), "foo_test");
  // The check functions of the repo's guest scripts (docs/style.md, section
  // 2: check_cold in write.sh).
  EXPECT_EQ(ShellTest("check_cold() {"), "check_cold");
  EXPECT_EQ(ShellTest("function check_held {"), "check_held");
  // Not a test name.
  EXPECT_EQ(ShellTest("regular_func() {"), std::nullopt);
  // A bare check helper, no check_* case.
  EXPECT_EQ(ShellTest("check() {"), std::nullopt);
  // Not a function declaration.
  EXPECT_EQ(ShellTest("if test_foo; then"), std::nullopt);
}

TEST(Weakens, StarlarkTestFindsStarlarkTestMacroCalls) {
  EXPECT_EQ(StarlarkTest("qemu_cc_test("), "qemu_cc_test");
  EXPECT_EQ(StarlarkTest("  cc_test("), "cc_test");
  // Not a test macro (no _test suffix).
  EXPECT_EQ(StarlarkTest("cc_library("), std::nullopt);
  // Not a call.
  EXPECT_EQ(StarlarkTest("cc_test = 1"), std::nullopt);
}

TEST(Weakens, NameAttributeFindsTheNameAttribute) {
  std::vector<std::string> call = {
      "qemu_cc_test(",
      "    name = \"weakens_test\",",
      "    size = \"small\",",
      ")",
  };
  EXPECT_EQ(NameAttribute(call), "weakens_test");
  // No name attribute: the identity is the macro kind, which the caller uses.
  std::vector<std::string> noname = {"qemu_cc_test(", "    size = \"small\",",
                                     ")"};
  EXPECT_EQ(NameAttribute(noname), std::nullopt);
}

TEST(Weakens, IsAssertionRecognizesAssertions) {
  EXPECT_TRUE(IsAssertion("EXPECT_EQ(a, 42);"));
  EXPECT_TRUE(IsAssertion("ASSERT_TRUE(x)"));
  EXPECT_TRUE(IsAssertion("  self.assertEqual(a, 42)"));
  EXPECT_TRUE(IsAssertion("\"expected output\""));
  EXPECT_TRUE(IsAssertion("'expected output'"));
  // Not an assertion.
  EXPECT_FALSE(IsAssertion("count = 42"));
  EXPECT_FALSE(IsAssertion("x = 1"));
}

TEST(Weakens, NormalizeReplacesLiteralsAndOperators) {
  // A changed literal.
  EXPECT_EQ(NormalizeAssertion("EXPECT_EQ(a, 42)"),
            NormalizeAssertion("EXPECT_EQ(a, 43)"));
  // A changed operator (the macro).
  EXPECT_EQ(NormalizeAssertion("EXPECT_EQ(a, 42)"),
            NormalizeAssertion("EXPECT_NE(a, 43)"));
  // A changed string literal.
  EXPECT_EQ(NormalizeAssertion("EXPECT_EQ(s, \"x\")"),
            NormalizeAssertion("EXPECT_EQ(s, \"y\")"));
  // A changed Python assertion value.
  EXPECT_EQ(NormalizeAssertion("self.assertEqual(a, 42)"),
            NormalizeAssertion("self.assertEqual(a, 43)"));
  // A changed Python assert method (the operator).
  EXPECT_EQ(NormalizeAssertion("self.assertEqual(a, 42)"),
            NormalizeAssertion("self.assertNotEqual(a, 43)"));
  // A name that starts `assert` but is not an assert method stays whole.
  EXPECT_NE(NormalizeAssertion("assertion(a, 42)"),
            NormalizeAssertion("assertEqual(a, 42)"));
  // Different identifiers are not the same assertion.
  EXPECT_NE(NormalizeAssertion("EXPECT_EQ(a, 42)"),
            NormalizeAssertion("EXPECT_EQ(b, 42)"));
}

TEST(Weakens, WaiverReadsTheWeakensTrailer) {
  // A trailer in the last paragraph.
  EXPECT_EQ(WeakensWaiver("subject\n\nbody\n\nWeakens: a reason\n"),
            "a reason");
  // No trailer.
  EXPECT_EQ(WeakensWaiver("subject\n\nbody\n"), std::nullopt);
  // An empty reason.
  EXPECT_EQ(WeakensWaiver("subject\n\nWeakens:\n"), std::nullopt);
  // A paragraph after the trailer.
  EXPECT_FALSE(
      WeakensWaiver("subject\n\nWeakens: a reason\n\ntrailing\n").has_value());
}

TEST(Weakens, ParseDiffReadsHunkLineNumbers) {
  std::string diff =
      "diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
      "index 1234567..89abcde\n"
      "--- a/dcfs/foo_test.cc\n"
      "+++ b/dcfs/foo_test.cc\n"
      "@@ -10,2 +10,2 @@\n"
      "-  EXPECT_EQ(a, 42);\n"
      "-  EXPECT_EQ(b, 43);\n"
      "+  EXPECT_EQ(a, 44);\n"
      "+  EXPECT_EQ(b, 45);\n";
  ASSERT_OK_AND_ASSIGN(std::vector<FileDiff> files, ParseWeakensDiff(diff));
  ASSERT_EQ(files.size(), 1);
  EXPECT_EQ(files[0].path, "dcfs/foo_test.cc");
  ASSERT_EQ(files[0].hunks.size(), 1);
  const DiffHunk &hunk = files[0].hunks[0];
  EXPECT_EQ(hunk.old_start, 10);
  EXPECT_EQ(hunk.old_count, 2);
  EXPECT_EQ(hunk.new_start, 10);
  EXPECT_EQ(hunk.new_count, 2);
  ASSERT_EQ(hunk.lines.size(), 4);
  EXPECT_EQ(hunk.lines[0].marker, '-');
  EXPECT_EQ(hunk.lines[0].text, "  EXPECT_EQ(a, 42);");
  EXPECT_EQ(hunk.lines[0].old_line, 10);
  EXPECT_EQ(hunk.lines[1].old_line, 11);
  EXPECT_EQ(hunk.lines[2].marker, '+');
  EXPECT_EQ(hunk.lines[2].new_line, 10);
  EXPECT_EQ(hunk.lines[3].new_line, 11);
}

TEST(Weakens, ParseDiffHandlesAddedAndDeletedFiles) {
  std::string diff =
      "diff --git a/dcfs/gone.cc b/dcfs/gone.cc\n"
      "deleted file mode 100644\n"
      "index 1234567..0000000\n"
      "--- a/dcfs/gone.cc\n"
      "+++ /dev/null\n"
      "@@ -1,1 +0,0 @@\n"
      "-old line\n"
      "diff --git a/dcfs/new.cc b/dcfs/new.cc\n"
      "new file mode 100644\n"
      "index 0000000..89abcde\n"
      "--- /dev/null\n"
      "+++ b/dcfs/new.cc\n"
      "@@ -0,0 +1,1 @@\n"
      "+new line\n";
  ASSERT_OK_AND_ASSIGN(std::vector<FileDiff> files, ParseWeakensDiff(diff));
  ASSERT_EQ(files.size(), 2);
  EXPECT_EQ(files[0].path, "dcfs/gone.cc");
  EXPECT_EQ(files[1].path, "dcfs/new.cc");
}

TEST(Weakens, FormatReportNamesTheFindings) {
  WeakensReport report;
  report.first = kFirst;
  report.last = kLast;
  WeakensCommit commit;
  commit.id = kLast;
  commit.findings.push_back({.kind = WeakensFindingKind::kDeletedTest,
                             .name = "FooTest.Works",
                             .file = "dcfs/foo_test.cc",
                             .line = 1,
                             .old_text = "TEST_F(FooTest, Works) {",
                             .new_text = ""});
  report.commits.push_back(std::move(commit));

  std::string text = FormatWeakensReport(report);
  EXPECT_THAT(text, HasSubstr("weakens: REJECTED"));
  // A refusal says the way out and names its rule.
  EXPECT_THAT(text, HasSubstr("fix: "));
  EXPECT_THAT(text, HasSubstr("`Weakens: REASON`"));
  EXPECT_THAT(text, HasSubstr("docs/rules/process/test-weakening.md"));
  EXPECT_THAT(text, HasSubstr("slice: aaaaaaaaaaaa..bbbbbbbbbbbb"));
  EXPECT_THAT(text, HasSubstr("commit bbbbbbbbbbbb:"));
  EXPECT_THAT(text, HasSubstr("deleted test case: FooTest.Works at "
                              "dcfs/foo_test.cc:1"));
  EXPECT_THAT(text, HasSubstr("- TEST_F(FooTest, Works) {"));
}

TEST(Weakens, FormatReportShowsAChangedValueAndAWaiver) {
  WeakensReport report;
  report.first = kFirst;
  report.last = kLast;
  WeakensCommit commit;
  commit.id = kLast;
  commit.findings.push_back({.kind = WeakensFindingKind::kChangedValue,
                             .name = "",
                             .file = "dcfs/foo_test.cc",
                             .line = 2,
                             .old_text = "EXPECT_EQ(a, 42);",
                             .new_text = "EXPECT_EQ(a, 43);"});
  commit.waiver = "the value moved";
  report.commits.push_back(std::move(commit));

  std::string text = FormatWeakensReport(report);
  EXPECT_THAT(text, HasSubstr("weakens: ACCEPTED"));
  EXPECT_THAT(text, testing::Not(HasSubstr("fix: ")));
  EXPECT_THAT(text, HasSubstr("changed expected value at dcfs/foo_test.cc:2"));
  EXPECT_THAT(text, HasSubstr("- EXPECT_EQ(a, 42);"));
  EXPECT_THAT(text, HasSubstr("+ EXPECT_EQ(a, 43);"));
  EXPECT_THAT(text, HasSubstr("Weakens: the value moved"));
}

TEST(Weakens, ACommitWithoutFindingsIsAccepted) {
  EXPECT_TRUE(WeakensCommit{}.Accepted());
}

// A slice whose first commit changes nothing and whose last is `diff`, with
// `entries` as its `Weakens:` lines.
ScriptedRunner WithEntries(std::string diff,
                           std::initializer_list<std::string_view> entries) {
  std::string message = "1.1: a change\n\n";
  for (std::string_view entry : entries) {
    absl::StrAppend(&message, "Weakens: ", entry, "\n");
  }
  return TwoCommits(std::move(diff), std::move(message));
}

// The history gate takes a waiver of a lost test in its own grammar only, so
// one that breaks the grammar is refused here, where the commit-msg hook
// looks, whether the diff has a finding or none.
TEST(Weakens, AWaiverThatTheGateCannotUseIsRefused) {
  for (std::string_view entry :
       {"//dcfs:foo_test: subsumed by //dcfs:bar_test.",
        "//dcfs:foo_test: subject deleted: dcfs/foo_test.cc",
        "//dcfs:foo_test: russ 2026-12-25: \"after the commit\"",
        "dcfs/foo_test.cc //dcfs:foo_test: moved to //dcfs:bar_test"}) {
    for (std::string_view diff : {kDeletedFileDiff, ""}) {
      ScriptedRunner runner = WithEntries(std::string(diff), {entry});
      ASSERT_OK_AND_ASSIGN(WeakensReport report,
                           CheckWeakens(runner, MakeOptions()));
      EXPECT_FALSE(report.Accepted()) << entry;
      EXPECT_THAT(FormatWeakensReport(report),
                  AllOf(HasSubstr("weakens: REJECTED"),
                        HasSubstr(absl::StrCat("`Weakens: ", entry,
                                               "` waives no test: "))));
    }
  }
}

// Each refused line is said to be of the commit that has it, whichever commits
// of the slice have others.
TEST(Weakens, AnUnusableWaiverNamesItsCommit) {
  ScriptedRunner runner =
      WithEntries("", {"//dcfs:a_test: moved to //dcfs:b_test",
                       "//dcfs:c_test: moved to //dcfs:d_test."});
  runner.answers[std::string("git log -1 --format=%B ") + kFirst] =
      Exit(0,
           "1.0: the base\n\nWeakens: none: docs\n"
           "Weakens: //dcfs:e_test: moved to //dcfs:f_test.\n");
  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));
  EXPECT_THAT(FormatWeakensReport(report),
              AllOf(HasSubstr("\naaaaaaaaaaaa: `Weakens: //dcfs:e_test: "),
                    HasSubstr("\nbbbbbbbbbbbb: `Weakens: //dcfs:c_test: "),
                    Not(HasSubstr("`Weakens: //dcfs:a_test: "))));
}

TEST(Weakens, AWaiverInTheGrammarOfTheGateIsAccepted) {
  for (std::string_view entry :
       {"//dcfs:foo_test: subsumed by //dcfs:bar_test, the same cases",
        "//dcfs:foo_test: subject deleted: dcfs/foo.cc",
        "//dcfs:foo_test: russ 2026-12-24: \"Yes please\"",
        "dcfs/foo_test.cc FooTest.Works: its check moved to //dcfs:bar_test"}) {
    ScriptedRunner runner = WithEntries(kDeletedFileDiff, {entry});
    ASSERT_OK_AND_ASSIGN(WeakensReport report,
                         CheckWeakens(runner, MakeOptions()));
    EXPECT_TRUE(report.Accepted()) << FormatWeakensReport(report);
  }
}

// The messages of a range without a finding are read for their waivers too.
TEST(Weakens, AnUnreadableMessageOrDateIsNoAcceptedRange) {
  for (std::string_view format : {"%B", "%as"}) {
    ScriptedRunner runner =
        WithEntries("", {"//dcfs:foo_test: moved to //dcfs:bar_test"});
    runner.answers[absl::StrCat("git log -1 --format=", format, " ", kLast)] =
        Exit(kFatal, "fatal: bad object\n");
    EXPECT_THAT(CheckWeakens(runner, MakeOptions()),
                StatusIs(absl::StatusCode::kInternal, HasSubstr("bad object")))
        << format;
  }
}

TEST(Weakens, AFailingGitLogIsAnError) {
  ScriptedRunner runner = TwoCommits(kDeletedFileDiff, "");
  runner.answers.erase(std::string("git log -1 --format=%B ") + kLast);
  EXPECT_THAT(
      CheckWeakens(runner, MakeOptions()),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("unscripted command")));
}

// A range with a finding reads the message of every commit of it, those
// without a finding too (a Weakens: trailer on any commit waives): one it
// cannot read is an error, not a missing waiver.
TEST(Weakens, AnUnreadableMessageOfAnotherCommitOfTheRangeIsAnError) {
  ScriptedRunner runner = TwoCommits(kDeletedFileDiff, "1.1: delete it\n");
  runner.answers[std::string("git log -1 --format=%B ") + kFirst] =
      Exit(kFatal, "fatal: bad object\n");
  EXPECT_THAT(CheckWeakens(runner, MakeOptions()),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("bad object")));
}

TEST(Weakens, ParseDiffReadsContextNoNewlineAndSeveralHunks) {
  std::string diff =
      "diff --git a/x_test.cc b/x_test.cc\n"
      "--- a/x_test.cc\n"
      "+++ b/x_test.cc\n"
      "@@ -1,2 +1,2 @@\n"
      " context\n"
      "-old\n"
      "+new\n"
      "\\ No newline at end of file\n"
      "@@ -10 +10 @@\n"
      "-b\n"
      "+c\n"
      "diff --git a/y b/y\n"
      "@@ -1 +1 @@\n"
      "-q\n"
      "+r\n"
      "\n";
  ASSERT_OK_AND_ASSIGN(std::vector<FileDiff> files, ParseWeakensDiff(diff));
  ASSERT_EQ(files.size(), 2);
  ASSERT_EQ(files[0].hunks.size(), 2);
  EXPECT_EQ(files[0].hunks[0].lines.size(), 3);
  EXPECT_EQ(files[0].hunks[1].old_start, 10);
  EXPECT_EQ(files[1].hunks.size(), 1);
}

TEST(Weakens, ParseDiffRefusesAHunkBeforeAnyFile) {
  EXPECT_THAT(ParseWeakensDiff("@@ -1 +1 @@\n"),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("before any")));
}

TEST(Weakens, ParseDiffRefusesUnreadableHunkHeaders) {
  std::vector<std::string> headers = {"@@ -1",       "@@ -1 +b @@",
                                      "@@ -a +1 @@", "@@ -1,x +1 @@",
                                      "@@ -1 x1 @@", "@@ -1 +1,y @@"};
  for (const std::string &header : headers) {
    std::string file = "diff --git a/x b/x\n";
    EXPECT_THAT(ParseWeakensDiff(absl::StrCat(file, header, "\n")),
                StatusIs(absl::StatusCode::kInternal,
                         HasSubstr("unreadable hunk header")))
        << header;
    // The same header after a good hunk is read at the hunk level.
    EXPECT_THAT(ParseWeakensDiff(
                    absl::StrCat(file, "@@ -1 +1 @@\n-a\n+b\n", header, "\n")),
                StatusIs(absl::StatusCode::kInternal,
                         HasSubstr("unreadable hunk header")))
        << header;
  }
}

TEST(Weakens, NameAttributeSkipsLinesThatAreNotAQuotedName) {
  std::vector<std::string> lines = {"srcs = [],",     "name",
                                    "name =",         "name = foo,",
                                    "name = \"open,", "  name = 'quoted',"};
  EXPECT_EQ(NameAttribute(lines), "quoted");
  lines.pop_back();
  EXPECT_EQ(NameAttribute(lines), std::nullopt);
}

TEST(Weakens, NormalizeReadsHexDecimalAndSuffixedNumbers) {
  EXPECT_EQ(NormalizeAssertion("EXPECT_EQ(x, 0x1Fu)"), "M(x, N)");
  EXPECT_EQ(NormalizeAssertion("y = 1.5f + 2. + 30UL"), "y = N + N + N");
  EXPECT_EQ(NormalizeAssertion("foo1 + 0X"), "foo1 + N");
}

TEST(Weakens, NormalizeReadsEscapedAndUnclosedLiterals) {
  EXPECT_EQ(NormalizeAssertion(R"(a = "x\"y" + '\'')"), "a = S + S");
  EXPECT_EQ(NormalizeAssertion(R"(a = "unclosed)"), "a = S");
  EXPECT_EQ(NormalizeAssertion(R"(a = "end\)"), "a = S");
}

TEST(Weakens, NormalizeAbsorbsPythonAssertMethodsOnly) {
  EXPECT_EQ(NormalizeAssertion("self.assertEqual(a, 1)"), "self.assert(a, N)");
  EXPECT_EQ(NormalizeAssertion("assert x"), "assert x");
  EXPECT_EQ(NormalizeAssertion("assertion(x)"), "assertion(x)");
  EXPECT_EQ(NormalizeAssertion("asser(x)"), "asser(x)");
}

TEST(Weakens, WaiverOfAnEmptyMessageOrOnlyBlankLinesIsNone) {
  EXPECT_EQ(WeakensWaiver(""), std::nullopt);
  EXPECT_EQ(WeakensWaiver("\n  \n\n"), std::nullopt);
  EXPECT_EQ(WeakensWaiver("subject\n\nWeakens: why\n\n\n"), "why");
}

TEST(Weakens, AStarlarkTestCallWithoutANameIsNamedByItsMacro) {
  std::string diff =
      "diff --git a/tools/BUILD.bazel b/tools/BUILD.bazel\n"
      "--- a/tools/BUILD.bazel\n"
      "+++ b/tools/BUILD.bazel\n"
      "@@ -10,3 +9,0 @@\n"
      "-qemu_cc_test(\n"
      "+other(\n"
      "-)\n";
  ScriptedRunner runner = TwoCommits(diff, "1.1: drop\n");
  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));
  ASSERT_EQ(report.commits.size(), 1);
  ASSERT_EQ(report.commits[0].findings.size(), 1);
  EXPECT_EQ(report.commits[0].findings[0].name, "qemu_cc_test");
}

TEST(Weakens, AnIdenticalAddedLineIsNotAChangedValue) {
  std::string diff =
      "diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
      "--- a/dcfs/foo_test.cc\n"
      "+++ b/dcfs/foo_test.cc\n"
      "@@ -5 +5 @@\n"
      "-  EXPECT_EQ(a, 42);\n"
      "+  EXPECT_EQ(a, 42);\n";
  ScriptedRunner runner = TwoCommits(diff, "1.1: move\n");
  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));
  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(report.commits, IsEmpty());
}

TEST(Weakens, CheckNamesWhichGitCallFailed) {
  ScriptedRunner none;
  WeakensOptions no_last = {.first = kFirst, .last = ""};
  EXPECT_THAT(CheckWeakens(none, no_last),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(CheckWeakens(none, MakeOptions()),
              StatusIs(absl::StatusCode::kInternal));

  ScriptedRunner first_only;
  first_only
      .answers["git rev-parse --verify " + std::string(kFirst) + "^{commit}"] =
      Exit(0, kFirst);
  EXPECT_THAT(CheckWeakens(first_only, MakeOptions()),
              StatusIs(absl::StatusCode::kInternal));

  ScriptedRunner no_list = first_only;
  no_list
      .answers["git rev-parse --verify " + std::string(kLast) + "^{commit}"] =
      Exit(0, kLast);
  EXPECT_THAT(CheckWeakens(no_list, MakeOptions()),
              StatusIs(absl::StatusCode::kInternal));

  ScriptedRunner lacks_diff = no_list;
  lacks_diff
      .answers["git rev-list --reverse " + std::string(kFirst) + ".." + kLast] =
      Exit(0, "");
  EXPECT_THAT(CheckWeakens(lacks_diff, MakeOptions()),
              StatusIs(absl::StatusCode::kInternal));
}

TEST(Weakens, AnUnreadableDiffIsAnError) {
  ScriptedRunner runner = TwoCommits("@@ -1 +1 @@\n", "msg\n");
  EXPECT_THAT(CheckWeakens(runner, MakeOptions()),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("before any")));
}

TEST(Weakens, DeclarationsThatAreNotDeclarationsAreNone) {
  EXPECT_EQ(ShellTest("foo_test"), std::nullopt);
  EXPECT_EQ(GtestCase("TEST(Foo)"), std::nullopt);
  EXPECT_EQ(GtestCase("TEST(, b)"), std::nullopt);
  EXPECT_EQ(GtestCase("TEST(a, )"), std::nullopt);
  EXPECT_EQ(PythonTest("def foo"), std::nullopt);
  EXPECT_EQ(PythonTest("def helper(x):"), std::nullopt);
  EXPECT_EQ(PythonTest("def (x):"), std::nullopt);
  EXPECT_EQ(StarlarkTest("foo_test"), std::nullopt);
  EXPECT_EQ(StarlarkTest("foo_test = 1"), std::nullopt);
}

TEST(Weakens, NormalizeEdgesOfNumbersNamesAndAsserts) {
  EXPECT_EQ(NormalizeAssertion("0"), "N");
  EXPECT_EQ(NormalizeAssertion("7"), "N");
  EXPECT_EQ(NormalizeAssertion("1."), "N");
  EXPECT_EQ(NormalizeAssertion("1.5"), "N");
  EXPECT_EQ(NormalizeAssertion("0y"), "Ny");
  EXPECT_EQ(NormalizeAssertion("5l + 2F"), "N + N");
  EXPECT_EQ(NormalizeAssertion("foobarbaz(x)"), "foobarbaz(x)");
  EXPECT_EQ(NormalizeAssertion("ASSERT_TRUE(x)"), "M(x)");
  EXPECT_EQ(NormalizeAssertion("_x"), "_x");
}

TEST(Weakens, ParseDiffReadsHeadersWithoutATailAndHunkEdges) {
  std::string diff =
      "diff --git a/x b/x\n"
      "@@ -1 +1\n"
      "-\n"
      "@x\n";
  ASSERT_OK_AND_ASSIGN(std::vector<FileDiff> files, ParseWeakensDiff(diff));
  ASSERT_EQ(files.size(), 1);
  EXPECT_EQ(files[0].hunks[0].lines.size(), 1);
  EXPECT_THAT(ParseWeakensDiff("diff --git a/x b/x\n@@ x +1 @@\n"),
              StatusIs(absl::StatusCode::kInternal));
}

TEST(Weakens, ADeletedPythonTestInAnUnclosedBuildCallIsFound) {
  std::string diff =
      "diff --git a/pkg/BUILD.bazel b/pkg/BUILD.bazel\n"
      "--- a/pkg/BUILD.bazel\n"
      "+++ b/pkg/BUILD.bazel\n"
      "@@ -1,2 +0,0 @@\n"
      "-foo_test(\n"
      "-    srcs = [],\n"
      "diff --git a/tools/a_test.py b/tools/a_test.py\n"
      "--- a/tools/a_test.py\n"
      "+++ b/tools/a_test.py\n"
      "@@ -3,2 +3,1 @@\n"
      " context\n"
      "-def test_gone(self):\n";
  ScriptedRunner runner = TwoCommits(diff, "1.1: drop\n");
  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));
  ASSERT_EQ(report.commits.size(), 1);
  std::vector<std::string> names;
  for (const WeakensFinding &finding : report.commits[0].findings) {
    names.push_back(finding.name);
  }
  EXPECT_THAT(names, ::testing::ElementsAre("foo_test", "test_gone"));
}

TEST(Weakens, AnUnrelatedAddedLineDoesNotHideAChangedValue) {
  std::string diff =
      "diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
      "--- a/dcfs/foo_test.cc\n"
      "+++ b/dcfs/foo_test.cc\n"
      "@@ -5 +5,2 @@\n"
      "-  EXPECT_LE(a, 42);\n"
      "+  int unrelated = 1;\n"
      "+  EXPECT_LE(a, 43);\n";
  ScriptedRunner runner = TwoCommits(diff, "1.1: change\n");
  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));
  ASSERT_EQ(report.commits.size(), 1);
  ASSERT_EQ(report.commits[0].findings.size(), 1);
  EXPECT_EQ(report.commits[0].findings[0].kind,
            WeakensFindingKind::kChangedValue);
}

// The findings of a commit whose diff is `diff`: none when it is accepted.
// The file it changes reads `old_file` before the commit and `new_file`
// after it, when they are given.
std::vector<WeakensFinding> FindingsOf(
    const std::string &diff, const std::optional<std::string> &old_file = {},
    const std::optional<std::string> &new_file = {}) {
  ScriptedRunner runner = TwoCommits(diff, "1.1: reformat\n");
  absl::StatusOr<std::vector<FileDiff>> files = ParseWeakensDiff(diff);
  EXPECT_TRUE(files.ok() && files->size() == 1);
  if (files.ok() && files->size() == 1) {
    std::string_view path = (*files)[0].path;
    if (old_file) runner.answers[ShowFile(true, path)] = Exit(0, *old_file);
    if (new_file) runner.answers[ShowFile(false, path)] = Exit(0, *new_file);
  }
  absl::StatusOr<WeakensReport> report = CheckWeakens(runner, MakeOptions());
  EXPECT_TRUE(report.ok()) << report.status();
  if (!report.ok() || report->commits.empty()) return {};
  return report->commits[0].findings;
}

// A rename that shifts the continuation lines of two calls by a column
// changes no value: each removed line pairs with the added line that equals
// it but for whitespace, not with the other call's line of the same shape.
TEST(Weakens, ReIndentedLinesOfTwoCallsAreNotChangedValues) {
  EXPECT_THAT(FindingsOf("diff --git a/tools/foo_test.py b/tools/foo_test.py\n"
                         "--- a/tools/foo_test.py\n"
                         "+++ b/tools/foo_test.py\n"
                         "@@ -10,2 +10,2 @@\n"
                         "-    body = _tar_gz({'DESCRIPTION': b'one',\n"
                         "-                    'APKINDEX': b'one'})\n"
                         "+    body = tar_gz({'DESCRIPTION': b'one',\n"
                         "+                   'APKINDEX': b'one'})\n"
                         "@@ -20,2 +20,2 @@\n"
                         "-    other = _tar_gz({'DESCRIPTION': b'two',\n"
                         "-                     'APKINDEX': b'two'})\n"
                         "+    other = tar_gz({'DESCRIPTION': b'two',\n"
                         "+                    'APKINDEX': b'two'})\n"),
              IsEmpty());
}

// Re-wrapped command lines whose words and literals are the same change no
// value, though a removed line and an added line normalize alike.
TEST(Weakens, ReWrappedLinesAreNotChangedValues) {
  EXPECT_THAT(FindingsOf("diff --git a/tools/foo_test.sh b/tools/foo_test.sh\n"
                         "--- a/tools/foo_test.sh\n"
                         "+++ b/tools/foo_test.sh\n"
                         "@@ -30,3 +30,3 @@\n"
                         "-expect 1 \\\n"
                         "-  \"refused\" HEAD\n"
                         "-expect 2 \"no verdict\"   HEAD\n"
                         "+expect 1 \"refused\" HEAD\n"
                         "+expect 2 \\\n"
                         "+  \"no verdict\" HEAD\n"),
              IsEmpty());
}

// A value changed in a line that is also re-wrapped is still a change: the
// hunk is reported whole.
TEST(Weakens, AChangedValueInAReWrappedLineIsAFinding) {
  std::vector<WeakensFinding> findings = FindingsOf(
      "diff --git a/tools/foo_test.sh b/tools/foo_test.sh\n"
      "--- a/tools/foo_test.sh\n"
      "+++ b/tools/foo_test.sh\n"
      "@@ -30,2 +30 @@\n"
      "-expect 1 \\\n"
      "-  \"refused\" HEAD\n"
      "+expect 1 \"rejected\" HEAD\n");
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].kind, WeakensFindingKind::kChangedValue);
  EXPECT_EQ(findings[0].line, 30);
  EXPECT_EQ(findings[0].old_text, "expect 1 \\\n  \"refused\" HEAD");
  EXPECT_EQ(findings[0].new_text, "expect 1 \"rejected\" HEAD");

  WeakensReport report{.first = kFirst, .last = kLast};
  report.commits.push_back({.id = kLast, .findings = findings});
  EXPECT_THAT(FormatWeakensReport(report),
              HasSubstr("    - expect 1 \\\n        \"refused\" HEAD\n"
                        "    + expect 1 \"rejected\" HEAD\n"));
}

// The findings of a one-line change of a C++ test file from `from` to `to`.
std::vector<WeakensFinding> FindingsOfCppLine(const std::string &from,
                                              const std::string &to) {
  return FindingsOf(
      absl::StrCat("diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
                   "--- a/dcfs/foo_test.cc\n"
                   "+++ b/dcfs/foo_test.cc\n"
                   "@@ -5 +5 @@\n-",
                   from, "\n+", to, "\n"));
}

// The findings of changing one line of the file `path` from `from` to `to`:
// `tmpl` is the file, with %% where the line is, so the files before and
// after are read.
std::vector<WeakensFinding> FindingsOfEditIn(const std::string &path,
                                             const std::string &tmpl,
                                             const std::string &from,
                                             const std::string &to) {
  size_t at = tmpl.find("%%");
  int line =
      1 + static_cast<int>(std::count(
              tmpl.begin(), tmpl.begin() + static_cast<ptrdiff_t>(at), '\n'));
  return FindingsOf(absl::StrCat("diff --git a/", path, " b/", path, "\n--- a/",
                                 path, "\n+++ b/", path, "\n@@ -", line, " +",
                                 line, " @@\n-", from, "\n+", to, "\n"),
                    absl::StrReplaceAll(tmpl, {{"%%", from}}),
                    absl::StrReplaceAll(tmpl, {{"%%", to}}));
}

// A change from one exact expectation to another is not a weakening: a
// literal, alone as a top-level argument of an EQ or STREQ or of a Python
// equality method, is the expected value itself.
TEST(Weakens, AnExactExpectationChangedToAnotherExactOneIsNoFinding) {
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(x, 5);", "  EXPECT_EQ(x, 6);"),
              IsEmpty());
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(x, -1);", "  EXPECT_EQ(x, -2);"),
              IsEmpty());
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_STREQ(Name(), \"a\");",
                                "  EXPECT_EQ(Name(), \"b\");"),
              IsEmpty());
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_STREQ(s, \"a\" \"b\");",
                                "  EXPECT_STREQ(s, \"a\" \"c\");"),
              IsEmpty());
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(ErrnoOf(loop.Run()), 11);",
                                "  EXPECT_EQ(ErrnoOf(loop.Run()), 4);"),
              IsEmpty());
  EXPECT_THAT(FindingsOfEditIn("dcfs/foo_test.cc",
                               "TEST(P, U) {\n  EXPECT_EQ(Usage(),\n"
                               "    %%\n  );\n}\n",
                               "\"usage: probe [--a]\\n\"",
                               "\"usage: probe [--a] [--b]\\n\""),
              IsEmpty());
  EXPECT_THAT(FindingsOf("diff --git a/tools/foo_test.py b/tools/foo_test.py\n"
                         "--- a/tools/foo_test.py\n"
                         "+++ b/tools/foo_test.py\n"
                         "@@ -5 +5 @@\n"
                         "-        self.assertEqual(got, 5)\n"
                         "+        self.assertEqual(got, 6)\n"),
              IsEmpty());
}

// EXPECT_TRUE becoming EXPECT_FALSE, the rest of the text the same whatever
// its argument, is one exact expectation for another.
TEST(Weakens, ATrueChangedToFalseIsNoFinding) {
  EXPECT_THAT(
      FindingsOfCppLine("  EXPECT_TRUE(Ready());", "  EXPECT_FALSE(Ready());"),
      IsEmpty());
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_TRUE(count <= 100);",
                                "  EXPECT_FALSE(count <= 100);"),
              IsEmpty());
}

// A THAT is never free, whatever its matchers and literals.
TEST(Weakens, AChangedLiteralOfAThatIsAFinding) {
  EXPECT_THAT(FindingsOfCppLine("  ASSERT_THAT(Run(), StatusIs(kA, \"x\"));",
                                "  ASSERT_THAT(Run(), StatusIs(kA, \"y\"));"),
              SizeIs(1));
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_THAT(s, Pointee(Eq(1)));",
                                "  EXPECT_THAT(s, Pointee(Eq(2)));"),
              SizeIs(1));
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_THAT(s, StatusIs(_, Eq(\"a\")));",
                                "  EXPECT_THAT(s, StatusIs(_, Eq(\"b\")));"),
              SizeIs(1));
  // Its first argument is examined too.
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_THAT(count <= 100, IsTrue());",
                                "  EXPECT_THAT(count <= 200, IsTrue());"),
              SizeIs(1));
  EXPECT_THAT(FindingsOfCppLine(
                  "  EXPECT_THAT(absl::StrContains(out, \"disk full\"), "
                  "IsTrue());",
                  "  EXPECT_THAT(absl::StrContains(out, \"disk\"), IsTrue());"),
              SizeIs(1));
}

// A number or literal that is not a top-level argument of its own, in a
// call, after an operator or in braces, is not the expected value.
TEST(Weakens, ALiteralInsideAnArgumentIsAFinding) {
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(offset % 4096, 0);",
                                "  EXPECT_EQ(offset % 512, 0);"),
              SizeIs(1));
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(std::min(used, 100), used);",
                                "  EXPECT_EQ(std::min(used, 200), used);"),
              SizeIs(1));
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(f(\"x\"), 1);",
                                "  EXPECT_EQ(f(\"y\"), 1);"),
              SizeIs(1));
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(v, std::vector<int>{1, 2});",
                                "  EXPECT_EQ(v, std::vector<int>{1, 3});"),
              SizeIs(1));
  // The name before a literal is part of its argument.
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(x, kLimit + 1);",
                                "  EXPECT_EQ(x, kLimit + 2);"),
              SizeIs(1));
}

// A name that looks like an encoding prefix is no digit separator's start,
// so the literal after it still hides nothing; and Python's // is no comment.
TEST(Weakens, AQuoteAfterANameOrASlashSlashHidesNothing) {
  EXPECT_THAT(
      FindingsOfCppLine("  EXPECT_THAT(Name(u8'a'), HasSubstr(\"x\"));",
                        "  EXPECT_THAT(Name(u8'a'), HasSubstr(\"y\"));"),
      SizeIs(1));
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(Get(u8'a', \"x\"), 1);",
                                "  EXPECT_EQ(Get(u8'a', \"y\"), 1);"),
              SizeIs(1));
  EXPECT_THAT(FindingsOfEditIn("tools/foo_test.py",
                               "def test_x(self):\n"
                               "    self.assertEqual(size // 4096, 2)\n"
                               "    WANTED = [\n"
                               "        %%,\n"
                               "    ]\n",
                               "\"a\"", "\"b\""),
              SizeIs(1));
  // The free side pins the reading: a quote after u8 read as a separator, or
  // Python's // read as a comment, would make these findings.
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(Get(u8'a'), 5);",
                                "  EXPECT_EQ(Get(u8'a'), 6);"),
              IsEmpty());
  EXPECT_THAT(FindingsOfEditIn("tools/foo_test.py",
                               "def test_x(self):\n"
                               "    self.assertEqual(size // 2,\n"
                               "                     %%,\n"
                               "                     \"why\")\n",
                               "\"disk full\"", "\"disk\""),
              IsEmpty());
}

// The findings of a one-line change of a Python test file.
std::vector<WeakensFinding> FindingsOfPyLine(const std::string &from,
                                             const std::string &to) {
  return FindingsOf(
      absl::StrCat("diff --git a/tools/foo_test.py b/tools/foo_test.py\n"
                   "--- a/tools/foo_test.py\n"
                   "+++ b/tools/foo_test.py\n"
                   "@@ -5 +5 @@\n-",
                   from, "\n+", to, "\n"));
}

// A trailing comment, in either syntax, is no part of an argument.
TEST(Weakens, ATrailingCommentIsNoArgument) {
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(x, 5);  // five",
                                "  EXPECT_EQ(x, 6);  // five"),
              IsEmpty());
  EXPECT_THAT(FindingsOfPyLine("    self.assertEqual(x, 5)  # five",
                               "    self.assertEqual(x, 6)  # five"),
              IsEmpty());
}

// A literal argument may carry an encoding or raw prefix, be a char, or be a
// number with digit separators; a name that holds a quote is no literal.
TEST(Weakens, ALiteralArgumentMayBePrefixedACharOrSeparated) {
  EXPECT_THAT(
      FindingsOfCppLine("  EXPECT_EQ(s, u8\"a\");", "  EXPECT_EQ(s, u8\"b\");"),
      IsEmpty());
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(s, R\"(a)\");",
                                "  EXPECT_EQ(s, R\"(b)\");"),
              IsEmpty());
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(c, 'a');", "  EXPECT_EQ(c, 'b');"),
              IsEmpty());
  EXPECT_THAT(
      FindingsOfCppLine("  EXPECT_EQ(x, 1'000);", "  EXPECT_EQ(x, 2'000);"),
      IsEmpty());
  EXPECT_THAT(FindingsOfPyLine("    self.assertEqual(s, b'a')",
                               "    self.assertEqual(s, b'b')"),
              IsEmpty());
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(Lb(\"a\"), 1);",
                                "  EXPECT_EQ(Lb(\"b\"), 1);"),
              SizeIs(1));
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(x, 1'g);", "  EXPECT_EQ(x, 2'g);"),
              SizeIs(1));
}

// A text that is not one whole call, or that changes more than a literal
// argument, is a finding; a call the line leaves open is free only in the
// arguments it completes.
TEST(Weakens, ATextThatIsNotOneCallOfLiteralsIsAFinding) {
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(x, 5); EXPECT_EQ(y, 1);",
                                "  EXPECT_EQ(x, 5); EXPECT_EQ(y, 2);"),
              SizeIs(1));
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ 1", "  EXPECT_EQ 2"), SizeIs(1));
  EXPECT_THAT(
      FindingsOfCppLine("  int y = 1; EXPECT_EQ", "  int y = 2; EXPECT_EQ"),
      SizeIs(1));
  EXPECT_THAT(FindingsOfCppLine("  int n = 1; EXPECT_EQ(x, 1);",
                                "  int n = 2; EXPECT_EQ(x, 1);"),
              SizeIs(1));
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(5,", "  EXPECT_EQ(6,"), IsEmpty());
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(x, 5", "  EXPECT_EQ(x, 6"),
              SizeIs(1));
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ (x, 5);", "  EXPECT_EQ (x, 6);"),
              IsEmpty());
}

// Two added lines that are free of a removed one: it pairs with the first.
TEST(Weakens, AnExactLineWithTwoExactCandidatesIsNoFinding) {
  EXPECT_THAT(FindingsOf("diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
                         "--- a/dcfs/foo_test.cc\n"
                         "+++ b/dcfs/foo_test.cc\n"
                         "@@ -10 +10,2 @@\n"
                         "-  EXPECT_EQ(count, 1);\n"
                         "+  EXPECT_EQ(count, 2);\n"
                         "+  EXPECT_EQ(count, 3);\n"),
              IsEmpty());
}

// A literal of an inequality, a substring or a regex is a bound: changing it
// loosens or tightens the bound, so it is a finding.
TEST(Weakens, AChangedBoundIsAFinding) {
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_LE(x, 100);", "  EXPECT_LE(x, 200);"),
              SizeIs(1));
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_THAT(s, HasSubstr(\"a b\"));",
                                "  EXPECT_THAT(s, HasSubstr(\"a\"));"),
              SizeIs(1));
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_NEAR(x, 1.0, 0.1);",
                                "  EXPECT_NEAR(x, 1.0, 0.5);"),
              SizeIs(1));
}

// A move to a looser kind is a finding, from an exact one or not.
TEST(Weakens, AMoveToALooserKindIsAFinding) {
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(x, 5);", "  EXPECT_GE(x, 5);"),
              SizeIs(1));
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(x, 5);", "  EXPECT_NE(x, 5);"),
              SizeIs(1));
}

// A matcher the check does not know is not exact.
TEST(Weakens, AnUnknownMatcherIsNotExact) {
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_THAT(x, Frobs(1));",
                                "  EXPECT_THAT(x, Frobs(2));"),
              SizeIs(1));
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_THAT(x, AnyOf(Eq(1), Eq(2)));",
                                "  EXPECT_THAT(x, AnyOf(Eq(1), Eq(3)));"),
              SizeIs(1));
}

// The same rule holds for a hunk the check pairs as a whole, re-wrapped.
TEST(Weakens, AReWrappedExactExpectationChangedIsNoFindingButABoundIs) {
  EXPECT_THAT(FindingsOf("diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
                         "--- a/dcfs/foo_test.cc\n"
                         "+++ b/dcfs/foo_test.cc\n"
                         "@@ -5,2 +5 @@\n"
                         "-  EXPECT_EQ(Render(),\n"
                         "-            \"a\");\n"
                         "+  EXPECT_EQ(Render(), \"b\");\n"),
              IsEmpty());
  EXPECT_THAT(FindingsOf("diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
                         "--- a/dcfs/foo_test.cc\n"
                         "+++ b/dcfs/foo_test.cc\n"
                         "@@ -5,2 +5 @@\n"
                         "-  EXPECT_LE(Render(),\n"
                         "-            100);\n"
                         "+  EXPECT_LE(Render(), 200);\n"),
              SizeIs(1));
}

// An earlier exact line that normalizes alike does not hide a loosening: the
// removed line pairs with the line that makes a finding, whether the lines
// are in other hunks or in its own.
TEST(Weakens, AnEarlierExactLineDoesNotHideALooserOne) {
  EXPECT_THAT(FindingsOf("diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
                         "--- a/dcfs/foo_test.cc\n"
                         "+++ b/dcfs/foo_test.cc\n"
                         "@@ -3,0 +4 @@\n"
                         "+  EXPECT_EQ(count, 9);\n"
                         "@@ -10 +11 @@\n"
                         "-  EXPECT_EQ(count, 1);\n"
                         "+  EXPECT_GE(count, 0);\n"),
              SizeIs(1));
  EXPECT_THAT(FindingsOf("diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
                         "--- a/dcfs/foo_test.cc\n"
                         "+++ b/dcfs/foo_test.cc\n"
                         "@@ -10 +10,2 @@\n"
                         "-  EXPECT_EQ(count, 1);\n"
                         "+  EXPECT_EQ(count, 9);\n"
                         "+  EXPECT_GE(count, 0);\n"),
              SizeIs(1));
}

// The argument of a predicate is a condition, so a literal in it is a bound:
// only a swap of TRUE and FALSE, the rest of the line the same, is free.
TEST(Weakens, ALiteralInAPredicateIsABound) {
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_TRUE(count <= 100);",
                                "  EXPECT_TRUE(count <= 200);"),
              SizeIs(1));
  EXPECT_THAT(
      FindingsOfCppLine("  EXPECT_TRUE(absl::StrContains(out, \"disk full\"));",
                        "  EXPECT_TRUE(absl::StrContains(out, \"disk\"));"),
      SizeIs(1));
  EXPECT_THAT(FindingsOf("diff --git a/tools/foo_test.py b/tools/foo_test.py\n"
                         "--- a/tools/foo_test.py\n"
                         "+++ b/tools/foo_test.py\n"
                         "@@ -5 +5 @@\n"
                         "-        self.assertTrue(\"disk full\" in out)\n"
                         "+        self.assertTrue(\"disk\" in out)\n"),
              SizeIs(1));
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_TRUE(count <= 100);",
                                "  EXPECT_FALSE(count <= 200);"),
              SizeIs(1));
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_TRUE(ok);", "  EXPECT_FALSE(ok);"),
              IsEmpty());
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_FALSE(ok);", "  EXPECT_TRUE(ok);"),
              IsEmpty());
  EXPECT_THAT(FindingsOf("diff --git a/tools/foo_test.py b/tools/foo_test.py\n"
                         "--- a/tools/foo_test.py\n"
                         "+++ b/tools/foo_test.py\n"
                         "@@ -5 +5 @@\n"
                         "-        self.assertTrue(ok)\n"
                         "+        self.assertFalse(ok)\n"),
              IsEmpty());
}

// An equality of a condition, or of a call taking a literal, is the
// predicate in another form: not exact.
TEST(Weakens, AnEqualityOfAConditionIsNotExact) {
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(count > 1, true);",
                                "  EXPECT_EQ(count > 2, true);"),
              SizeIs(1));
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(Has(\"a\"), true);",
                                "  EXPECT_EQ(Has(\"b\"), true);"),
              SizeIs(1));
  EXPECT_THAT(FindingsOf("diff --git a/tools/foo_test.py b/tools/foo_test.py\n"
                         "--- a/tools/foo_test.py\n"
                         "+++ b/tools/foo_test.py\n"
                         "@@ -5 +5 @@\n"
                         "-        self.assertEqual(\"a\" in out, True)\n"
                         "+        self.assertEqual(\"b\" in out, True)\n"),
              SizeIs(1));
  // A member access and a literal that is an argument itself are exact.
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(p->size(), 1);",
                                "  EXPECT_EQ(p->size(), 2);"),
              IsEmpty());
}

// A line that is only string literals is exact only inside the statement of
// an exact assertion that is no predicate, read from the file's contents.
TEST(Weakens, ALiteralLineIsJudgedByItsStatement) {
  constexpr char kFile[] = "dcfs/foo_test.cc";
  constexpr char kPy[] = "tools/foo_test.py";
  EXPECT_THAT(FindingsOfEditIn(kPy,
                               "    def test_x(self):\n"
                               "        self.assertIn(\n"
                               "            %%,\n"
                               "            out,\n"
                               "        )\n",
                               "\"error: disk full\"", "\"error\""),
              SizeIs(1));
  EXPECT_THAT(FindingsOfEditIn(kFile,
                               "TEST(A, B) {\n"
                               "  EXPECT_THAT(out, HasSubstr(\n"
                               "      \"error: \"\n"
                               "      %%\n"
                               "  ));\n"
                               "}\n",
                               "\"disk full\"", "\"disk\""),
              SizeIs(1));
  EXPECT_THAT(FindingsOfEditIn(kFile,
                               "const char *kWant[] = {\n"
                               "    %%,\n"
                               "};\n",
                               "\"error: disk full\"", "\"error\""),
              SizeIs(1));
  EXPECT_THAT(FindingsOfEditIn(kFile,
                               "TEST(A, B) {\n"
                               "  EXPECT_TRUE(absl::StrContains(\n"
                               "      out,\n"
                               "      %%\n"
                               "  ));\n"
                               "}\n",
                               "\"disk full\"", "\"disk\""),
              SizeIs(1));
  EXPECT_THAT(FindingsOfEditIn(kFile,
                               "TEST(A, B) {\n"
                               "  EXPECT_EQ(out,\n"
                               "      %%\n"
                               "  );\n"
                               "}\n",
                               "\"disk full\"", "\"disk\""),
              IsEmpty());
  EXPECT_THAT(FindingsOfEditIn(kFile,
                               "TEST(A, B) {\n"
                               "  EXPECT_THAT(out, Contains(\n"
                               "      %%));\n"
                               "}\n",
                               "\"disk full\"", "\"disk\""),
              SizeIs(1));
  // An element of an exact list is exact.
  EXPECT_THAT(FindingsOfEditIn(kFile,
                               "TEST(A, B) {\n"
                               "  EXPECT_THAT(out, ElementsAre(\n"
                               "      %%,\n"
                               "      \"b\"));\n"
                               "}\n",
                               "\"disk full\"", "\"disk\""),
              IsEmpty());
  // Several literals of one argument, in an equality: free.
  EXPECT_THAT(FindingsOfEditIn(kFile,
                               "TEST(A, B) {\n"
                               "  EXPECT_EQ(out,\n"
                               "      \"a\"\n"
                               "      %%\n"
                               "  );\n"
                               "}\n",
                               "\"disk full\"", "\"disk\""),
              IsEmpty());
  // A literal of another argument than a literal-only one: a finding.
  EXPECT_THAT(FindingsOfEditIn(kFile,
                               "TEST(A, B) {\n"
                               "  EXPECT_EQ(out,\n"
                               "      Join(\n"
                               "      %%\n"
                               "  ));\n"
                               "}\n",
                               "\"disk full\"", "\"disk\""),
              SizeIs(1));
  // Without the file's contents the statement is unknown.
  EXPECT_THAT(FindingsOfCppLine("    \"usage\"", "    \"usage 2\""), SizeIs(1));
  // An assertion above, closed, is not the statement of a later table.
  EXPECT_THAT(FindingsOfEditIn(kFile,
                               "TEST(A, B) {\n"
                               "  EXPECT_EQ(a, 1);  // it's\n"
                               "  const char *kWant[] = {\n"
                               "      %%,\n"
                               "  };\n"
                               "}\n",
                               "\"a\"", "\"b\""),
              SizeIs(1));
  // A stray closer above, a char literal and a statement that is not closed.
  EXPECT_THAT(FindingsOfEditIn(kFile,
                               ")\n"
                               "TEST(A, B) {\n"
                               "  EXPECT_EQ(c,\n"
                               "      %%\n"
                               "  );\n"
                               "}\n",
                               "'a'", "'b'"),
              IsEmpty());
  EXPECT_THAT(FindingsOfEditIn(kFile,
                               "TEST(A, B) {\n"
                               "  EXPECT_EQ(out,\n"
                               "      %%\n",
                               "\"a\"", "\"b\""),
              SizeIs(1));
  // A semicolon after the literal makes the argument more than literals.
  EXPECT_THAT(FindingsOfEditIn(kFile,
                               "TEST(A, B) {\n"
                               "  EXPECT_EQ(out,\n"
                               "      %%\n"
                               "  );\n"
                               "}\n",
                               "\"a\";", "\"b\";"),
              SizeIs(1));
  // A line after the end of a multi-line literal starts inside it.
  EXPECT_THAT(FindingsOfEditIn(kFile,
                               "TEST(A, B) {\n"
                               "  EXPECT_EQ(out, R\"x(a\n"
                               "%%\n"
                               "  );\n"
                               "}\n",
                               "\"q)x\" \"c\"", "\"q)x\" \"d\""),
              IsEmpty());
  // The same with an argument that is more than literals.
  EXPECT_THAT(FindingsOfEditIn(kFile,
                               "TEST(A, B) {\n"
                               "  EXPECT_EQ(out, R\"x(a\n"
                               "%%\n"
                               "  );\n"
                               "}\n",
                               "\"q)x\" + c", "\"q)x\" + d"),
              SizeIs(1));
  // A line the contents do not have.
  EXPECT_THAT(FindingsOf("diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
                         "--- a/dcfs/foo_test.cc\n"
                         "+++ b/dcfs/foo_test.cc\n"
                         "@@ -9 +9 @@\n"
                         "-    \"a\"\n"
                         "+    \"b\"\n",
                         "x\ny\n", "x\ny\n"),
              SizeIs(1));
  // Two statements of different languages are not one group.
  EXPECT_THAT(FindingsOf("diff --git a/tools/foo_test.py b/tools/foo_test.py\n"
                         "--- a/tools/foo_test.py\n"
                         "+++ b/tools/foo_test.py\n"
                         "@@ -2 +2 @@\n"
                         "-    \"a\"\n"
                         "+    \"b\"\n",
                         "EXPECT_EQ(out,\n    \"a\"\n)\n",
                         "self.assertEqual(out,\n    \"b\"\n)\n"),
              SizeIs(1));
}

// A name that changes is free only within a set of equal strength.
TEST(Weakens, AMoveBetweenKindsIsFreeOnlyWithinASetOfEqualStrength) {
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_STREQ(a, \"x\");",
                                "  EXPECT_STRCASEEQ(a, \"x\");"),
              SizeIs(1));
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_STRCASEEQ(a, \"x\");",
                                "  EXPECT_STREQ(a, \"x\");"),
              SizeIs(1));
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_STRCASEEQ(a, \"x\");",
                                "  EXPECT_STRCASEEQ(a, \"y\");"),
              SizeIs(1));
  EXPECT_THAT(
      FindingsOfCppLine("  EXPECT_STREQ(a, \"x\");", "  EXPECT_EQ(a, \"y\");"),
      IsEmpty());
  auto python = [](std::string_view from, std::string_view to) {
    return FindingsOf(
        absl::StrCat("diff --git a/tools/foo_test.py b/tools/foo_test.py\n"
                     "--- a/tools/foo_test.py\n"
                     "+++ b/tools/foo_test.py\n"
                     "@@ -5 +5 @@\n-        self.",
                     from, "(a, b)\n+        self.", to, "(a, b)\n"));
  };
  EXPECT_THAT(python("assertEqual", "assertCountEqual"), SizeIs(1));
  EXPECT_THAT(python("assertTrue", "assertIsNotNone"), SizeIs(1));
  EXPECT_THAT(python("assertIsNone", "assertFalse"), SizeIs(1));
  EXPECT_THAT(python("assertIs", "assertIsNone"), SizeIs(1));
  EXPECT_THAT(python("assertCountEqual", "assertEqual"), SizeIs(1));
  EXPECT_THAT(python("assertEqual", "assertListEqual"), IsEmpty());
  EXPECT_THAT(python("assertDictEqual", "assertTupleEqual"), IsEmpty());
  EXPECT_THAT(python("assertTrue", "assertFalse"), IsEmpty());
  EXPECT_THAT(FindingsOf("diff --git a/tools/foo_test.py b/tools/foo_test.py\n"
                         "--- a/tools/foo_test.py\n"
                         "+++ b/tools/foo_test.py\n"
                         "@@ -5 +5 @@\n"
                         "-        self.assertCountEqual(a, [1])\n"
                         "+        self.assertCountEqual(a, [2])\n"),
              SizeIs(1));
}

// A quote after a digit is a digit separator, not a char literal that runs
// to the end of the line and hides the matcher after it.
TEST(Weakens, ADigitSeparatorIsNoCharLiteral) {
  EXPECT_THAT(
      FindingsOfCppLine("  EXPECT_THAT(Wait(1'000), HasSubstr(\"timed out\"));",
                        "  EXPECT_THAT(Wait(1'000), HasSubstr(\"t\"));"),
      SizeIs(1));
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(Wait(0xFF'FF), 1);",
                                "  EXPECT_EQ(Wait(0xFF'FF), 2);"),
              IsEmpty());
  // A hex group after a separator may start with a letter, and one number
  // may hold several separators.
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(Read(), 0xDEAD'BEEF);",
                                "  EXPECT_EQ(Read(), 0xDEAD'BEE0);"),
              IsEmpty());
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(Read(), 0xAB'CD'EF);",
                                "  EXPECT_EQ(Read(), 0xAB'CD'E0);"),
              IsEmpty());
  EXPECT_THAT(FindingsOfCppLine("  EXPECT_EQ(Read(), 1'000'000);",
                                "  EXPECT_EQ(Read(), 1'000'001);"),
              IsEmpty());
}

// A value changed in a re-indented line is still a change.
TEST(Weakens, AChangedValueInAReIndentedLineIsAFinding) {
  std::vector<WeakensFinding> findings = FindingsOf(
      "diff --git a/tools/foo_test.py b/tools/foo_test.py\n"
      "--- a/tools/foo_test.py\n"
      "+++ b/tools/foo_test.py\n"
      "@@ -10,2 +10,2 @@\n"
      "-    body = _tar_gz({'DESCRIPTION': b'one',\n"
      "-                    'APKINDEX': b'one'})\n"
      "+    body = tar_gz({'DESCRIPTION': b'one',\n"
      "+                   'APKINDEX': b'uno'})\n");
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].line, 11);
  EXPECT_EQ(findings[0].new_text, "                   'APKINDEX': b'uno'})");
}

// Whitespace inside a string literal is the literal's: "a b" becoming
// "a  b" changes the value, though the line is also re-indented.
TEST(Weakens, WhitespaceInsideALiteralIsAChangedValue) {
  std::vector<WeakensFinding> findings = FindingsOf(
      "diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
      "--- a/dcfs/foo_test.cc\n"
      "+++ b/dcfs/foo_test.cc\n"
      "@@ -5 +5 @@\n"
      "-  EXPECT_THAT(Render(), HasSubstr(\"a b\"));\n"
      "+    EXPECT_THAT(Render(),  HasSubstr(\"a  b\"));\n");
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].old_text,
            "  EXPECT_THAT(Render(), HasSubstr(\"a b\"));");
  EXPECT_EQ(findings[0].new_text,
            "    EXPECT_THAT(Render(),  HasSubstr(\"a  b\"));");
}

// Two hunks that swap two expected values change both: a removed line does
// not pair with the equal added line of another hunk.
TEST(Weakens, ValuesSwappedBetweenHunksAreChangedValues) {
  std::vector<WeakensFinding> findings = FindingsOf(
      "diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
      "--- a/dcfs/foo_test.cc\n"
      "+++ b/dcfs/foo_test.cc\n"
      "@@ -10 +10 @@\n"
      "-  EXPECT_LE(r, 1);\n"
      "+  EXPECT_LE(r, 2);\n"
      "@@ -20 +20 @@\n"
      "-  EXPECT_LE(r, 2);\n"
      "+  EXPECT_LE(r, 1);\n");
  ASSERT_EQ(findings.size(), 2);
  EXPECT_EQ(findings[0].line, 10);
  EXPECT_EQ(findings[0].new_text, "  EXPECT_LE(r, 2);");
  EXPECT_EQ(findings[1].line, 20);
  EXPECT_EQ(findings[1].new_text, "  EXPECT_LE(r, 1);");
}

// An assertion moved unchanged to another hunk changes no value.
TEST(Weakens, AnAssertionMovedToAnotherHunkIsNotAChangedValue) {
  EXPECT_THAT(FindingsOf("diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
                         "--- a/dcfs/foo_test.cc\n"
                         "+++ b/dcfs/foo_test.cc\n"
                         "@@ -10 +9,0 @@\n"
                         "-  EXPECT_EQ(r, 1);\n"
                         "@@ -20,0 +20 @@\n"
                         "+  EXPECT_EQ(r, 1);\n"),
              IsEmpty());
}

// Whitespace inside a raw string literal is the literal's, quotes inside it
// included: R"(say "a b")" becoming R"(say "a  b")" changes the value.
TEST(Weakens, WhitespaceInsideARawLiteralIsAChangedValue) {
  std::vector<WeakensFinding> findings = FindingsOf(
      "diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
      "--- a/dcfs/foo_test.cc\n"
      "+++ b/dcfs/foo_test.cc\n"
      "@@ -5 +5 @@\n"
      "-  EXPECT_THAT(Render(), HasSubstr(R\"(say \"a b\")\"));\n"
      "+    EXPECT_THAT(Render(), HasSubstr(R\"(say \"a  b\")\"));\n");
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].kind, WeakensFindingKind::kChangedValue);
  EXPECT_EQ(findings[0].line, 5);
}

// Whitespace inside a later line of a raw string literal that spans lines is
// the literal's, though the line opening it is a context line.
TEST(Weakens, WhitespaceInsideALaterLineOfARawLiteralIsAChangedValue) {
  std::vector<WeakensFinding> findings = FindingsOf(
      "diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
      "--- a/dcfs/foo_test.cc\n"
      "+++ b/dcfs/foo_test.cc\n"
      "@@ -5,3 +5,3 @@\n"
      "   EXPECT_THAT(Lint(), HasSubstr(R\"(\n"
      "-  EXPECT_EQ(a,  1);\n"
      "+  EXPECT_EQ(a, 1);\n"
      "   )\"));\n");
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].line, 6);
  EXPECT_EQ(findings[0].old_text, "  EXPECT_EQ(a,  1);");
  EXPECT_EQ(findings[0].new_text, "  EXPECT_EQ(a, 1);");
}

// A quoted line inside a raw string literal that spans lines keeps its
// whitespace too.
TEST(Weakens, WhitespaceInsideAQuotedLineOfARawLiteralIsAChangedValue) {
  std::vector<WeakensFinding> findings = FindingsOf(
      "diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
      "--- a/dcfs/foo_test.cc\n"
      "+++ b/dcfs/foo_test.cc\n"
      "@@ -5,3 +5,3 @@\n"
      "   EXPECT_EQ(Render(), R\"(first\n"
      "-\"quoted  word\"\n"
      "+\"quoted word\"\n"
      "   last)\");\n");
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].line, 6);
}

// Re-indenting the code around a raw string literal that spans lines, its
// lines unchanged, changes no value.
TEST(Weakens, ReIndentingAroundAMultiLineRawLiteralIsNotAChangedValue) {
  EXPECT_THAT(FindingsOf("diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
                         "--- a/dcfs/foo_test.cc\n"
                         "+++ b/dcfs/foo_test.cc\n"
                         "@@ -5,3 +5,3 @@\n"
                         "-  EXPECT_EQ(Render(),  R\"x(a\n"
                         "-  \"b  c\")x\");\n"
                         "-  EXPECT_EQ(Other(),   \"d\");\n"
                         "+    EXPECT_EQ(Render(), R\"x(a\n"
                         "+  \"b  c\")x\");\n"
                         "+    EXPECT_EQ(Other(), \"d\");\n"),
              IsEmpty());
}

// A raw string literal opened more than three lines above a -U0 hunk: the
// hunk's line is inside it, so its whitespace is the literal's, read from the
// file at each side of the commit.
TEST(Weakens, ALineInsideARawLiteralOpenedAboveTheHunkKeepsItsWhitespace) {
  std::vector<WeakensFinding> findings = FindingsOf(
      "diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
      "--- a/dcfs/foo_test.cc\n"
      "+++ b/dcfs/foo_test.cc\n"
      "@@ -6 +6 @@\n"
      "-  \"name\":\t1\n"
      "+  \"name\": 1\n",
      "TEST(Render, Json) {\n"
      "  EXPECT_EQ(Render(), R\"({\n"
      "first\n"
      "second\n"
      "third\n"
      "  \"name\":\t1\n"
      "})\");\n"
      "}\n",
      "TEST(Render, Json) {\n"
      "  EXPECT_EQ(Render(), R\"({\n"
      "first\n"
      "second\n"
      "third\n"
      "  \"name\": 1\n"
      "})\");\n"
      "}\n");
  EXPECT_THAT(findings, IsEmpty());
}

// The twin with a non-exact assertion: the whitespace is the literal's, so
// the change is a finding, for the statement as a whole.
TEST(Weakens, WhitespaceInARawLiteralOfAHasSubstrIsAChangedValue) {
  std::string old_file =
      "TEST(Render, Json) {\n"
      "  EXPECT_THAT(Render(), HasSubstr(R\"({\n"
      "first\n"
      "  \"name\":\t1\n"
      "})\"));\n"
      "}\n";
  std::string new_file = old_file;
  new_file.replace(new_file.find('\t'), 1, " ");
  std::vector<WeakensFinding> findings = FindingsOf(
      "diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
      "--- a/dcfs/foo_test.cc\n"
      "+++ b/dcfs/foo_test.cc\n"
      "@@ -4 +4 @@\n"
      "-  \"name\":\t1\n"
      "+  \"name\": 1\n",
      old_file, new_file);
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].line, 2);
  EXPECT_EQ(findings[0].old_text,
            "  EXPECT_THAT(Render(), HasSubstr(R\"({\nfirst\n"
            "  \"name\":\t1\n})\"));");
  EXPECT_EQ(findings[0].new_text,
            "  EXPECT_THAT(Render(), HasSubstr(R\"({\nfirst\n"
            "  \"name\": 1\n})\"));");
}

// The same with a raw literal that has an encoding prefix and a delimiter:
// u8R"x(...)x".
TEST(Weakens, ALineInsideAPrefixedRawLiteralKeepsItsWhitespace) {
  std::string old_file =
      "TEST(Render, Json) {\n"
      "  EXPECT_EQ(Render(), u8R\"x({\n"
      "first )\"\n"
      "second\n"
      "third\n"
      "  \"name\":\t1\n"
      "})x\");\n"
      "}\n";
  std::string new_file = old_file;
  new_file.replace(new_file.find('\t'), 1, " ");
  std::vector<WeakensFinding> findings = FindingsOf(
      "diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
      "--- a/dcfs/foo_test.cc\n"
      "+++ b/dcfs/foo_test.cc\n"
      "@@ -6 +6 @@\n"
      "-  \"name\":\t1\n"
      "+  \"name\": 1\n",
      old_file, new_file);
  EXPECT_THAT(findings, IsEmpty());
}

// The twin with a regex matcher.
TEST(Weakens, WhitespaceInAPrefixedRawLiteralOfAMatcherIsAChangedValue) {
  std::string old_file =
      "TEST(Render, Json) {\n"
      "  EXPECT_THAT(Render(), ContainsRegex(u8R\"x({\n"
      "first )\"\n"
      "  \"name\":\t1\n"
      "})x\"));\n"
      "}\n";
  std::string new_file = old_file;
  new_file.replace(new_file.find('\t'), 1, " ");
  std::vector<WeakensFinding> findings = FindingsOf(
      "diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
      "--- a/dcfs/foo_test.cc\n"
      "+++ b/dcfs/foo_test.cc\n"
      "@@ -4 +4 @@\n"
      "-  \"name\":\t1\n"
      "+  \"name\": 1\n",
      old_file, new_file);
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].line, 2);
}

// A Python triple-quoted string opened above the hunk is a literal too.
TEST(Weakens, ALineInsideATripleQuotedStringKeepsItsWhitespace) {
  std::string old_file =
      "def test_render(self):\n"
      "    self.assertEqual(render(), \"\"\"{\n"
      "first\n"
      "second\n"
      "third\n"
      "  \"name\":\t1\n"
      "}\"\"\")\n";
  std::string new_file = old_file;
  new_file.replace(new_file.find('\t'), 1, " ");
  std::vector<WeakensFinding> findings = FindingsOf(
      "diff --git a/tools/foo_test.py b/tools/foo_test.py\n"
      "--- a/tools/foo_test.py\n"
      "+++ b/tools/foo_test.py\n"
      "@@ -6 +6 @@\n"
      "-  \"name\":\t1\n"
      "+  \"name\": 1\n",
      old_file, new_file);
  EXPECT_THAT(findings, IsEmpty());
}

// The twin with assertIn.
TEST(Weakens, WhitespaceInATripleQuotedStringOfAssertInIsAChangedValue) {
  std::string old_file =
      "def test_render(self):\n"
      "    self.assertIn(\"\"\"{\n"
      "first\n"
      "  \"name\":\t1\n"
      "}\"\"\", render())\n";
  std::string new_file = old_file;
  new_file.replace(new_file.find('\t'), 1, " ");
  std::vector<WeakensFinding> findings = FindingsOf(
      "diff --git a/tools/foo_test.py b/tools/foo_test.py\n"
      "--- a/tools/foo_test.py\n"
      "+++ b/tools/foo_test.py\n"
      "@@ -4 +4 @@\n"
      "-  \"name\":\t1\n"
      "+  \"name\": 1\n",
      old_file, new_file);
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].line, 2);
}

// Outside any literal the same change is layout.
TEST(Weakens, TheSameLineOutsideALiteralIsLayout) {
  std::string old_file =
      "TEST(Render, Json) {\n"
      "  std::string s = R\"(a)\";\n"
      "  EXPECT_THAT(f(), ElementsAre(\n"
      "  \"name\",\t1));\n"
      "}\n";
  std::string new_file = old_file;
  new_file.replace(new_file.find('\t'), 1, " ");
  EXPECT_THAT(FindingsOf("diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
                         "--- a/dcfs/foo_test.cc\n"
                         "+++ b/dcfs/foo_test.cc\n"
                         "@@ -4 +4 @@\n"
                         "-  \"name\",\t1));\n"
                         "+  \"name\", 1));\n",
                         old_file, new_file),
              IsEmpty());
}

TEST(Weakens, AnUnscriptedCommandIsAnError) {
  ScriptedRunner runner;  // nothing scripted
  EXPECT_THAT(
      CheckWeakens(runner, MakeOptions()),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("unscripted command")));
}

// A diff of one changed assertion line in dcfs/foo_test.cc.
constexpr char kChangedLineDiff[] =
    "diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
    "--- a/dcfs/foo_test.cc\n"
    "+++ b/dcfs/foo_test.cc\n"
    "@@ -5 +5 @@\n"
    "-  EXPECT_LE(a, 1);\n"
    "+  EXPECT_LE(a, 2);\n";

// git failing to show a file for any reason but a path not in the revision
// is no verdict: the file is not read as empty.
TEST(Weakens, AFileGitCannotShowIsAnError) {
  ScriptedRunner runner = TwoCommits(kChangedLineDiff, "1.1: change\n");
  runner.answers[ShowFile(false, "dcfs/foo_test.cc")] =
      Exit(kFatal, "fatal: unable to read 0123456789abcdef\n");
  EXPECT_THAT(
      CheckWeakens(runner, MakeOptions()),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("unable to read")));
}

// The same for a failure whose message names another path.
TEST(Weakens, AnotherPathMissingIsAnError) {
  ScriptedRunner runner = TwoCommits(kChangedLineDiff, "1.1: change\n");
  runner.answers[ShowFile(true, "dcfs/foo_test.cc")] =
      NoSuchPath(true, "dcfs/other_test.cc");
  EXPECT_THAT(CheckWeakens(runner, MakeOptions()),
              StatusIs(absl::StatusCode::kInternal));
}

// A root commit has no parent: its files are absent before it.
TEST(Weakens, ARootCommitsParentHasNoFiles) {
  ScriptedRunner runner = TwoCommits(kChangedLineDiff, "1.1: change\n");
  runner.answers[ShowFile(true, "dcfs/foo_test.cc")] = Exit(
      kFatal, absl::StrCat("fatal: invalid object name '", kLast, "^'.\n"));
  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));
  ASSERT_EQ(report.commits.size(), 1);
  EXPECT_EQ(report.commits[0].findings.size(), 1);
}

// git's own words for a path not in the revision, at either side, read as
// an absent file and not an error.
TEST(Weakens, APathNotInTheRevisionIsAnAbsentFile) {
  ScriptedRunner runner = TwoCommits(kChangedLineDiff, "1.1: change\n");
  runner.answers[ShowFile(true, "dcfs/foo_test.cc")] = Exit(
      kFatal, absl::StrCat("fatal: path 'dcfs/foo_test.cc' exists on disk, "
                           "but not in '",
                           kLast, "^'\n"));
  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));
  ASSERT_EQ(report.commits.size(), 1);
}

TEST(Weakens, AnEmptyFirstIsAnError) {
  ScriptedRunner runner;
  WeakensOptions options = {.first = "", .last = kLast};
  EXPECT_THAT(CheckWeakens(runner, options),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

// ---- The expectation files (weakens_lists.h)
// ----------------------------------

// One file of a scripted commit: its text before and after.
struct FileEdit {
  std::string path;
  std::string before;
  std::string after;
};

FileEdit Edit(std::string path, std::string before, std::string after) {
  return {.path = std::move(path),
          .before = std::move(before),
          .after = std::move(after)};
}

// The slice's last commit changes each of `edits` (the diff of each is one
// line: the check reads the two whole files) and has the message `message`.
ScriptedRunner EditCommit(const std::vector<FileEdit> &edits,
                          std::string message = "1.1: change\n") {
  std::string diff;
  for (const FileEdit &edit : edits) {
    absl::StrAppend(&diff, "diff --git a/", edit.path, " b/", edit.path,
                    "\n--- a/", edit.path, "\n+++ b/", edit.path,
                    "\n@@ -1 +1 @@\n-x\n+y\n");
  }
  ScriptedRunner runner = TwoCommits(diff, std::move(message));
  for (const FileEdit &edit : edits) {
    runner.answers[ShowFile(true, edit.path)] = Exit(0, edit.before);
    runner.answers[ShowFile(false, edit.path)] = Exit(0, edit.after);
  }
  return runner;
}

// The findings of the commit that changes the file `path` from `before` to
// `after`.
std::vector<WeakensFinding> FindingsOfEdits(
    const std::vector<FileEdit> &edits) {
  ScriptedRunner runner = EditCommit(edits);
  absl::StatusOr<WeakensReport> report = CheckWeakens(runner, MakeOptions());
  EXPECT_TRUE(report.ok()) << report.status();
  if (!report.ok() || report->commits.empty()) return {};
  return report->commits[0].findings;
}

// The entries the commit loosens, in the order reported.
std::vector<std::string> Loosened(const std::string &path,
                                  const std::string &before,
                                  const std::string &after) {
  std::vector<std::string> names;
  for (const WeakensFinding &finding :
       FindingsOfEdits({Edit(path, before, after)})) {
    EXPECT_EQ(finding.kind, WeakensFindingKind::kLoosened);
    EXPECT_EQ(finding.file, path);
    EXPECT_THAT(finding.rule, Not(IsEmpty()));
    names.push_back(finding.name);
  }
  return names;
}

// A version bump of the module and a quoted line of the formal harness are no
// expected value of a test: the weakens check reads main's set of test files.
TEST(Weakens, AModuleBumpAndAFormalHarnessStringAreNoFinding) {
  std::string diff =
      "diff --git a/MODULE.bazel b/MODULE.bazel\n"
      "--- a/MODULE.bazel\n"
      "+++ b/MODULE.bazel\n"
      "@@ -10,1 +10,1 @@\n"
      "-    \"1.0\",\n"
      "+    \"1.1\",\n"
      "diff --git a/formal/trace_validate.sh b/formal/trace_validate.sh\n"
      "--- a/formal/trace_validate.sh\n"
      "+++ b/formal/trace_validate.sh\n"
      "@@ -3,1 +3,1 @@\n"
      "-\"x\"\n"
      "+\"y\"\n";
  ScriptedRunner runner = TwoCommits(diff, "1.1: bump\n");
  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));
  EXPECT_TRUE(report.Accepted());
  for (const WeakensCommit &commit : report.commits) {
    EXPECT_THAT(commit.findings, IsEmpty());
  }
}

constexpr char kNeeds[] = "test/qemu/test_needs.txt";
constexpr char kIoBudgets[] = "test/qemu/guest/io_budgets.txt";
constexpr char kSyscallBudgets[] = "test/qemu/guest/syscall_budgets.txt";
constexpr char kExt4Failures[] =
    "test/qemu/guest/xfstests.ext4.expected_failures";
constexpr char kExt4Notrun[] = "test/qemu/guest/xfstests.ext4.notrun";

TEST(WeakensLists, ARaisedBudgetIsAFinding) {
  std::vector<WeakensFinding> findings = FindingsOfEdits(
      {Edit(kIoBudgets,
            "# header\n//t:a reads 43   # observed 42..43\n//t:a writes 7\n",
            "# header\n//t:a reads 44   # observed 42..44\n//t:a writes 7\n")});

  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].kind, WeakensFindingKind::kLoosened);
  EXPECT_EQ(findings[0].name, "//t:a reads");
  EXPECT_EQ(findings[0].file, kIoBudgets);
  EXPECT_EQ(findings[0].line, 2);
  EXPECT_EQ(findings[0].old_text, "//t:a reads 43   # observed 42..43");
  EXPECT_EQ(findings[0].new_text, "//t:a reads 44   # observed 42..44");
  EXPECT_THAT(findings[0].rule, HasSubstr("budget"));
}

TEST(WeakensLists, ALoweredOrAddedBudgetIsNoFinding) {
  EXPECT_THAT(Loosened(kIoBudgets, "//t:a reads 43\n", "//t:a reads 40\n"),
              IsEmpty());
  EXPECT_THAT(Loosened(kIoBudgets, "//t:a reads 43\n",
                       "//t:a reads 43\n//t:a writes 3\n"),
              IsEmpty());
}

TEST(WeakensLists, ARemovedBudgetLineIsAFinding) {
  EXPECT_THAT(
      Loosened(kSyscallBudgets, "a backing 3\na sync 0\n", "a backing 3\n"),
      ElementsAre("a sync"));
}

TEST(WeakensLists, ACommitThatTightensAndLoosensReportsTheLoosening) {
  EXPECT_THAT(Loosened(kSyscallBudgets, "a backing 3\nb backing 9\n",
                       "a backing 2\nb backing 10\n"),
              ElementsAre("b backing"));
}

TEST(WeakensLists, AReorderedOrCommentedBudgetFileIsNoFinding) {
  EXPECT_THAT(Loosened(kSyscallBudgets, "a backing 3\nb backing 9\n",
                       "# why\nb backing 9\n\na backing 3   # seen 2..3\n"),
              IsEmpty());
}

TEST(WeakensLists, AnAddedExpectedFailureIsAFinding) {
  std::vector<WeakensFinding> findings = FindingsOfEdits(
      {Edit(kExt4Failures, "# header\ngeneric/001 a\n",
            "# header\ngeneric/001 a\ngeneric/002 now it fails\n")});

  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].name, "generic/002");
  EXPECT_EQ(findings[0].line, 3);
  EXPECT_EQ(findings[0].old_text, "");
  EXPECT_EQ(findings[0].new_text, "generic/002 now it fails");
  EXPECT_THAT(findings[0].rule, HasSubstr("list"));
}

TEST(WeakensLists, ARemovedExpectedFailureIsNoFinding) {
  EXPECT_THAT(Loosened(kExt4Failures, "generic/001 a\ngeneric/002 b\n",
                       "generic/001 a\n"),
              IsEmpty());
}

TEST(WeakensLists, EveryListKindReadsAnAddedEntry) {
  for (std::string_view file :
       {"fault_ace_mixed.expected_failures", "pjdfstest.ext4.backing_failures",
        "pjdfstest.xfs.expected_failures", "sibylfs.btrfs.backing_divergences",
        "sibylfs.ext4.expected_divergences", "xfstests.excluded",
        "xfstests.xfs.excluded", "xfstests.slow", "xfstests.btrfs.slow",
        "xfstests.xfs.notrun", "xfstests.slow.ext4.notrun",
        "xfstests.skipped_reasons"}) {
    std::string path = absl::StrCat("test/qemu/guest/", file);
    EXPECT_THAT(Loosened(path, "# c\nold\n", "# c\nold\nnew\n"),
                ElementsAre("new"))
        << path;
  }
}

TEST(WeakensLists, AnEntryIsTheFirstWordExceptWhereTheLineIsTheEntry) {
  // pjdfstest's and sibylfs's lines are one word; fault_ace_mixed's entry is
  // the sequence before the TAB; a skipped-reasons line is one regex.
  EXPECT_THAT(
      Loosened("test/qemu/guest/fault_ace_mixed.expected_failures",
               "unlink a b c\twhy\n", "unlink a b c\twhy\nrename a b c\tr\n"),
      ElementsAre("rename a b c"));
  EXPECT_THAT(Loosened("test/qemu/guest/xfstests.skipped_reasons",
                       "needs a block device\n",
                       "needs a block device\nno such [a-z]+ here\n"),
              ElementsAre("no such [a-z]+ here"));
}

TEST(WeakensLists, ARewordedReasonIsNoFindingWhereTheRunnerDoesNotCheckIt) {
  EXPECT_THAT(Loosened(kExt4Failures, "generic/001 a\n", "generic/001 b\n"),
              IsEmpty());
  EXPECT_THAT(Loosened("test/qemu/guest/xfstests.excluded", "generic/001 a\n",
                       "generic/001 b\n"),
              IsEmpty());
  EXPECT_THAT(Loosened("test/qemu/guest/xfstests.slow", "generic/001 17.3: a\n",
                       "generic/001 17.3: b\n"),
              IsEmpty());
}

TEST(WeakensLists, AChangedNotRunReasonIsAFinding) {
  std::vector<WeakensFinding> findings = FindingsOfEdits(
      {Edit(kExt4Notrun, "generic/009 fiemap failed\ngeneric/010 not built\n",
            "generic/009 a reason that skips more\ngeneric/010 not built\n")});

  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].name, "generic/009");
  EXPECT_EQ(findings[0].old_text, "generic/009 fiemap failed");
  EXPECT_EQ(findings[0].new_text, "generic/009 a reason that skips more");
  EXPECT_THAT(findings[0].rule, HasSubstr("reason"));
}

TEST(WeakensLists, AnEntryMovedBetweenListsIsAnAdditionInTheSecond) {
  std::vector<WeakensFinding> findings = FindingsOfEdits(
      {Edit(kExt4Failures, "generic/001 a\ngeneric/002 b\n", "generic/001 a\n"),
       Edit("test/qemu/guest/xfstests.xfs.expected_failures", "generic/001 a\n",
            "generic/001 a\ngeneric/002 b\n")});

  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].file, "test/qemu/guest/xfstests.xfs.expected_failures");
  EXPECT_EQ(findings[0].name, "generic/002");
}

TEST(WeakensLists, AReorderedOrCommentedListIsNoFinding) {
  EXPECT_THAT(Loosened(kExt4Failures, "generic/001 a\ngeneric/002 b\n",
                       "# new header\ngeneric/002 b\n\ngeneric/001 a\n"),
              IsEmpty());
}

TEST(WeakensLists, ALoweredOrRemovedCountIsAFinding) {
  constexpr char kChecks[] = "test/qemu/guest/pjdfstest.checks";
  EXPECT_THAT(Loosened(kChecks, "# c\nrename 2386\nchown 1497\n",
                       "# c\nrename 2385\nchown 1497\n"),
              ElementsAre("rename"));
  EXPECT_THAT(Loosened(kChecks, "rename 2386\nchown 1497\n", "chown 1497\n"),
              ElementsAre("rename"));
}

TEST(WeakensLists, ARaisedOrAddedCountIsNoFinding) {
  constexpr char kChecks[] = "test/qemu/guest/pjdfstest.checks";
  EXPECT_THAT(Loosened(kChecks, "rename 2386\n", "rename 2390\n"), IsEmpty());
  EXPECT_THAT(Loosened(kChecks, "rename 2386\n", "rename 2386\nrest 5\n"),
              IsEmpty());
}

TEST(WeakensLists, AnAddedNeedThatNarrowsWhereATestRunsIsAFinding) {
  EXPECT_THAT(Loosened(kNeeds, "//a:t | smp | two CPUs\n",
                       "//a:t | smp | two CPUs\n//a:t | real_time | races\n"
                       "//b:t | kvm | reads the accelerator\n"),
              ElementsAre("//a:t | real_time", "//b:t | kvm"));
}

constexpr char kQemuBuildFile[] = "test/qemu/BUILD.bazel";
constexpr char kOldBuild[] =
    "xfstests_test(\n    name = \"old_test\",\n    fstype = \"ext4\",\n)\n";
constexpr char kNewBuild[] =
    "xfstests_test(\n    name = \"old_test\",\n    fstype = \"ext4\",\n)\n"
    "xfstests_test(\n    name = \"added_test\",\n    fstype = \"ext4\",\n)\n";

// The names of the needs findings of a commit that changes the BUILD file
// from `old_build` to `new_build` and the needs file from `before` to
// `after`.
std::vector<std::string> LoosenedNeeds(const std::string &old_build,
                                       const std::string &new_build,
                                       const std::string &before,
                                       const std::string &after) {
  std::vector<std::string> names;
  for (const WeakensFinding &finding :
       FindingsOfEdits({Edit(kQemuBuildFile, old_build, new_build),
                        Edit(kNeeds, before, after)})) {
    if (finding.file == kNeeds) names.push_back(finding.name);
  }
  return names;
}

TEST(WeakensLists, ANeedRowOfATestTheCommitAddsIsNoFinding) {
  EXPECT_THAT(LoosenedNeeds(kOldBuild, kNewBuild, "//a:t | smp | x\n",
                            "//a:t | smp | x\n"
                            "//test/qemu:added_test | aio | libaio\n"
                            "//test/qemu:added_test | real_time | races\n"),
              IsEmpty());
}

TEST(WeakensLists, ANeedRowOfATestThatExistedIsAFindingEvenWithAnAddedTest) {
  EXPECT_THAT(LoosenedNeeds(kOldBuild, kNewBuild, "",
                            "//test/qemu:added_test | real_time | races\n"
                            "//test/qemu:old_test | real_time | races\n"),
              ElementsAre("//test/qemu:old_test | real_time"));
}

TEST(WeakensLists, ANeedRowOfALabelNoBuildFileHasIsAFinding) {
  // The commit adds `added_test`, not `other_test`; and a name in another
  // package is another label.
  EXPECT_THAT(LoosenedNeeds(kOldBuild, kNewBuild, "",
                            "//test/qemu:other_test | real_time | races\n"
                            "//tools:added_test | real_time | races\n"),
              ElementsAre("//test/qemu:other_test | real_time",
                          "//tools:added_test | real_time"));
}

TEST(WeakensLists, ANameBuiltWithAPercentIsNoLabelAndExemptsNoRow) {
  // A generated target's name is a pattern: its rows are judged as before.
  EXPECT_THAT(
      LoosenedNeeds(kOldBuild,
                    absl::StrCat(kOldBuild,
                                 "xfstests_test(\n    name = \"gen_%s_test\" % "
                                 "x,\n)\n"),
                    "", "//test/qemu:gen_%s_test | real_time | races\n"),
      ElementsAre("//test/qemu:gen_%s_test | real_time"));
}

TEST(WeakensLists, ANeedRowIsAFindingWhenTheBuildFileAddsNoTarget) {
  EXPECT_THAT(LoosenedNeeds(kNewBuild, kNewBuild, "",
                            "//test/qemu:added_test | real_time | races\n"),
              ElementsAre("//test/qemu:added_test | real_time"));
}

TEST(WeakensLists, ANeedRowOfATargetAddedByAnotherBuildFileIsNoFinding) {
  EXPECT_THAT(
      LoosenedNeeds("", "", "", "//tools:added_test | real_time | races\n"),
      ElementsAre("//tools:added_test | real_time"));
  std::vector<WeakensFinding> findings = FindingsOfEdits(
      {Edit(kNeeds, "", "//tools:added_test | real_time | races\n"),
       Edit("tools/BUILD.bazel", "",
            "cc_test(\n    name = \"added_test\",\n)\n")});
  EXPECT_THAT(findings, IsEmpty());
}

TEST(WeakensLists, ANeedTheCheckDerivesBothWaysIsNoFinding) {
  EXPECT_THAT(Loosened(kNeeds, "//a:t | smp | two CPUs\n",
                       "//a:t | smp | two CPUs\n//a:t | module_btrfs | b\n"
                       "//a:t | nfs_server | x\n//a:t | io_counters | y\n"
                       "//a:t | cpus_faster | z\n"),
              IsEmpty());
}

TEST(WeakensLists, ARemovedRowOfAnUnderivedNeedIsAFinding) {
  // A person's claim either way: without smp a race test runs without
  // parallelism; without kvm or real_time, emulated or under time travel.
  EXPECT_THAT(Loosened(kNeeds, "//a:t | smp | two CPUs\n//a:t | kvm | x\n",
                       "//a:t | kvm | x\n"),
              ElementsAre("//a:t | smp"));
  EXPECT_THAT(Loosened(kNeeds, "//a:t | kvm | x\n//a:t | real_time | y\n", ""),
              ElementsAre("//a:t | kvm", "//a:t | real_time"));
}

TEST(WeakensLists, AChangedNeedIsARemovalAndAnAddition) {
  EXPECT_THAT(Loosened(kNeeds, "//a:t | smp | two CPUs\n",
                       "//a:t | second_cpu | one CPU that exists\n"),
              ElementsAre("//a:t | smp"));
  EXPECT_THAT(Loosened(kNeeds, "//a:t | kvm | x\n", "//a:t | real_time | y\n"),
              ElementsAre("//a:t | kvm", "//a:t | real_time"));
}

TEST(WeakensLists, ARemovedOrRewordedRowOfADerivedNeedIsNoFinding) {
  EXPECT_THAT(
      Loosened(kNeeds, "//a:t | smp | two CPUs\n//a:t | module_xfs | x\n",
               "//a:t | smp | two CPUs, measured\n"),
      IsEmpty());
}

TEST(WeakensLists, ANeedOutsideTheVocabularyIsFlaggedBothWays) {
  EXPECT_THAT(Loosened(kNeeds, "", "//a:t | made_up | x\n"),
              ElementsAre("//a:t | made_up"));
  EXPECT_THAT(Loosened(kNeeds, "//a:t | made_up | x\n", ""),
              ElementsAre("//a:t | made_up"));
}

TEST(WeakensLists, EveryNeedOfTheVocabularyIsDerivedOrFlaggedBothWays) {
  for (const std::string &need : NeedVocabulary()) {
    std::string row = absl::StrCat("//a:t | ", need, " | x\n");
    bool held = IsDerivedBothWays(need) || need == "cpus_faster";
    SCOPED_TRACE(need);
    EXPECT_EQ(Loosened(kNeeds, "", row).empty(), held);
    EXPECT_EQ(Loosened(kNeeds, row, "").empty(), held);
  }
}

TEST(WeakensLists, AWhitespaceChangeOfASkippedReasonRegexIsAFinding) {
  // The runner takes the raw line as an awk regex: a trailing space matters.
  constexpr char kSkipped[] = "test/qemu/guest/xfstests.skipped_reasons";
  EXPECT_THAT(
      Loosened(kSkipped, "^fuse does not \n^b$\n", "^fuse does not\n^b$\n"),
      ElementsAre("^fuse does not"));
  EXPECT_THAT(Loosened(kSkipped, "^fuse does not\n", ""), IsEmpty());
}

TEST(WeakensLists, AnAddedUmlProvidedNeedIsAFinding) {
  constexpr char kUml[] = "test/qemu/uml_provides.txt";
  EXPECT_THAT(Loosened(kUml, "# c\nio_counters | why\n",
                       "# c\nio_counters | why\nreal_time | clock\n"),
              ElementsAre("real_time"));
  EXPECT_THAT(Loosened(kUml, "io_counters | why\nreal_time | clock\n",
                       "io_counters | other why\n"),
              IsEmpty());
}

TEST(WeakensLists, AnAddedUmlExtProvidedNeedIsAFinding) {
  constexpr char kExt[] = "test/qemu/uml_ext_provides.txt";
  EXPECT_THAT(Loosened(kExt, "# c\nvirtio_disk_names | why\n",
                       "# c\nvirtio_disk_names | why\nreal_time | clock\n"),
              ElementsAre("real_time"));
  EXPECT_THAT(Loosened(kExt, "virtio_disk_names | why\nreal_time | clock\n",
                       "virtio_disk_names | other why\n"),
              IsEmpty());
}

TEST(WeakensLists, ALooserKernelConfigRowIsAFinding) {
  constexpr char kConfig[] = "test/qemu/need_kernel_config.txt";
  std::string row = "aio | CONFIG_AIO=y CONFIG_X=y | src\n";
  EXPECT_THAT(Loosened(kConfig, row, "aio | CONFIG_AIO=y | src\n"),
              ElementsAre("aio"));
  EXPECT_THAT(Loosened(kConfig, row, "# aio is gone\n"), ElementsAre("aio"));
  EXPECT_THAT(Loosened(kConfig, row, "aio | not a kernel option: no | src\n"),
              ElementsAre("aio"));
  EXPECT_THAT(Loosened(kConfig, "aio | CONFIG_AIO=y | src\n",
                       "aio | CONFIG_AIO=y CONFIG_X=y | a new source\n"),
              IsEmpty());
  EXPECT_THAT(
      Loosened(kConfig, "aio | CONFIG_AIO=y | src\n",
               "aio | CONFIG_AIO=y | src\nquota | CONFIG_QUOTA=y | s\n"),
      IsEmpty());
}

TEST(WeakensLists, AnyChangeOfAGoldenLineIsAFinding) {
  constexpr char kGolden[] = "test/qemu/guest/sync_point.golden";
  std::string golden = "# c\nsyncfs\nunless P: fsync\nfstatfs\n";
  EXPECT_THAT(Loosened(kGolden, golden, "# c\nsyncfs\nunless P: fsync\n"),
              ElementsAre("fstatfs"));
  EXPECT_THAT(Loosened(kGolden, golden, golden + "extra\n"),
              ElementsAre("extra"));
  EXPECT_THAT(
      Loosened(kGolden, golden, "# c\nsyncfs\nunless P: fsync\nfsync\n"),
      ElementsAre("fstatfs", "fsync"));
  EXPECT_THAT(
      Loosened(kGolden, golden, "# other\nfstatfs\nunless P: fsync\nsyncfs\n"),
      IsEmpty());
}

TEST(WeakensLists, ABaselineEntryAddedOrWithItsMessageChangedIsAFinding) {
  constexpr char kBaseline[] = "third_party/pynfs/baseline.txt";
  std::string line = "LOCK1 40 FAILURE FAILURE msg one";
  EXPECT_THAT(Loosened(kBaseline, absl::StrCat("# c\n", line, " | why\n"),
                       absl::StrCat("# c\n", line,
                                    " | why\nLOCK2 41 PASS "
                                    "FAILURE other | why two\n")),
              ElementsAre("LOCK2 41 PASS FAILURE other"));
  EXPECT_THAT(Loosened(kBaseline, absl::StrCat(line, " | why\n"),
                       "LOCK1 40 FAILURE FAILURE a broader message | why\n"),
              ElementsAre("LOCK1 40 FAILURE FAILURE a broader message"));
}

TEST(WeakensLists, ABaselineWhyIsFreeText) {
  constexpr char kBaseline[] = "third_party/pynfs/baseline.txt";
  EXPECT_THAT(Loosened(kBaseline, "LOCK1 40 FAILURE FAILURE m | one\n",
                       "LOCK1 40 FAILURE FAILURE m | another\n"),
              IsEmpty());
}

TEST(WeakensLists, AFileOfTheSameNameElsewhereIsNotRead) {
  EXPECT_THAT(
      Loosened("tools/testdata/xfstests.excluded", "a 1\n", "a 1\nb 2\n"),
      IsEmpty());
  EXPECT_THAT(Loosened("docs/io_budgets.txt", "a b 1\n", "a b 9\n"), IsEmpty());
}

TEST(WeakensLists, ATrailerWaivesTheLoosening) {
  ScriptedRunner runner =
      EditCommit({Edit(kIoBudgets, "//t:a reads 43\n", "//t:a reads 44\n")},
                 "1.1: a new test\n\nWeakens: the test now also writes\n");

  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));

  EXPECT_TRUE(report.Accepted());
  ASSERT_EQ(report.commits.size(), 1);
  EXPECT_EQ(report.commits[0].waiver, "the test now also writes");
}

TEST(Weakens, AFunctionIsNamedByItsWholeQualifiedName) {
  ScriptedRunner runner = EditCommit({Edit(
      "dcfs/x_test.cc", "void Waiter::Running() {\n  EXPECT_EQ(a, 1);\n}\n",
      "void Waiter::Running() {\n}\n")});
  runner.answers[std::string("git log -1 --format=%B ") + kFirst] =
      Exit(0, FirstMessage("Waiter::Running is gone"));
  ASSERT_OK_AND_ASSIGN(WeakensReport named,
                       CheckWeakens(runner, MakeOptions()));
  ASSERT_EQ(named.commits.size(), 1);
  EXPECT_EQ(named.commits[0].findings[0].name, "Waiter::Running");
  EXPECT_TRUE(named.Accepted());
  runner.answers[std::string("git log -1 --format=%B ") + kFirst] =
      Exit(0, FirstMessage("Running is gone"));
  ASSERT_OK_AND_ASSIGN(WeakensReport alone,
                       CheckWeakens(runner, MakeOptions()));
  EXPECT_FALSE(alone.Accepted());
}

TEST(WeakensLists, AReasonOfAnotherCommitWaivesAListOnlyByNamingItsFile) {
  ScriptedRunner unrelated =
      EditCommit({Edit(kIoBudgets, "//t:a reads 43\n", "//t:a reads 44\n")});
  unrelated.answers[std::string("git log -1 --format=%B ") + kFirst] =
      Exit(0, "1.0: base\n\nWeakens: an unrelated thing\n");
  ASSERT_OK_AND_ASSIGN(WeakensReport refused,
                       CheckWeakens(unrelated, MakeOptions()));
  EXPECT_FALSE(refused.Accepted());
  ScriptedRunner named =
      EditCommit({Edit(kIoBudgets, "//t:a reads 43\n", "//t:a reads 44\n")});
  named.answers[std::string("git log -1 --format=%B ") + kFirst] =
      Exit(0, absl::StrCat("1.0: base\n\nWeakens: ", kIoBudgets, " moves\n"));
  ASSERT_OK_AND_ASSIGN(WeakensReport accepted,
                       CheckWeakens(named, MakeOptions()));
  EXPECT_TRUE(accepted.Accepted());
}

TEST(WeakensLists, AFileOfManyLoosenedEntriesIsReportedInPart) {
  constexpr int kMany = 25;  // five more than the report shows of a file
  std::string after;
  for (int i = 0; i < kMany; ++i) absl::StrAppend(&after, "generic/", i, "\n");
  ScriptedRunner runner = EditCommit({Edit(kExt4Failures, "", after)});
  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));

  std::string text = FormatWeakensReport(report);

  EXPECT_FALSE(report.Accepted());
  EXPECT_EQ(report.commits[0].findings.size(), kMany);
  EXPECT_THAT(text, HasSubstr("generic/19\n"));
  EXPECT_THAT(text, Not(HasSubstr("generic/20\n")));
  EXPECT_THAT(text,
              HasSubstr("... and 5 more in " + std::string(kExt4Failures)));
}

constexpr char kCounts[] = "dcfs/transaction_counts.txt";

TEST(WeakensLists, ARaisedTransactionOrCommitCountIsAFinding) {
  std::vector<WeakensFinding> findings = FindingsOfEdits(
      {Edit(kCounts, "# header\nunlink 4 4\ncreate 5 5   # why\n",
            "# header\nunlink 5 4\ncreate 5 6   # why\n")});

  ASSERT_EQ(findings.size(), 2);
  EXPECT_EQ(findings[0].kind, WeakensFindingKind::kLoosened);
  EXPECT_EQ(findings[0].name, "unlink");
  EXPECT_EQ(findings[0].line, 2);
  EXPECT_EQ(findings[0].old_text, "unlink 4 4");
  EXPECT_EQ(findings[0].new_text, "unlink 5 4");
  EXPECT_THAT(findings[0].rule, HasSubstr("raised"));
  EXPECT_EQ(findings[1].name, "create");
  EXPECT_EQ(findings[1].new_text, "create 5 6   # why");
}

TEST(WeakensLists, ALoweredOrAddedTransactionCountIsNoFinding) {
  EXPECT_THAT(Loosened(kCounts, "unlink 4 4\n", "unlink 3 4\n"), IsEmpty());
  EXPECT_THAT(Loosened(kCounts, "unlink 4 4\n", "unlink 4 2\n"), IsEmpty());
  EXPECT_THAT(Loosened(kCounts, "unlink 4 4\n", "unlink 4 4\ncreate 9 9\n"),
              IsEmpty());
  EXPECT_THAT(Loosened(kCounts, "unlink 4 4\ncreate 5 5\n",
                       "# why\ncreate 5 5\n\nunlink 4 4  # seen\n"),
              IsEmpty());
}

TEST(WeakensLists, ADroppedTransactionCaseIsAFinding) {
  EXPECT_THAT(Loosened(kCounts, "unlink 4 4\ncreate 5 5\n", "create 5 5\n"),
              ElementsAre("unlink"));
}

TEST(WeakensLists, ARemovalWithAnAdditionIsOneFindingAndARenameIsBoth) {
  EXPECT_THAT(
      Loosened(kCounts, "unlink 4 4\ncreate 5 5\n", "create 5 5\nmkdir 3 3\n"),
      ElementsAre("unlink"));
  EXPECT_THAT(Loosened(kCounts, "unlink 4 4\n", "remove 4 4\n"),
              ElementsAre("unlink"));
}

TEST(WeakensLists, ADeletedTransactionCountsFileReportsEveryCase) {
  constexpr int kCases = 25;  // five more than the report shows of a file
  std::string before = "# header\n";
  for (int i = 0; i < kCases; ++i) {
    absl::StrAppend(&before, "case", i, " 1 1\n");
  }
  ScriptedRunner runner = EditCommit({Edit(kCounts, before, "")});
  runner.answers[ShowFile(false, kCounts)] = NoSuchPath(false, kCounts);
  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));

  std::string text = FormatWeakensReport(report);

  EXPECT_FALSE(report.Accepted());
  EXPECT_EQ(report.commits[0].findings.size(), kCases);
  EXPECT_THAT(text, HasSubstr("... and 5 more in " + std::string(kCounts)));
}

TEST(WeakensLists, AMalformedTransactionLineIsAFindingNamingTheRule) {
  for (std::string bad : {"unlink 4", "unlink four 4", "unlink 4 4 4", "4 4 4",
                          "unlink 4 -", "unlink"}) {
    std::vector<WeakensFinding> findings =
        FindingsOfEdits({Edit(kCounts, "unlink 4 4\n", "create 1 1\n" + bad)});
    ASSERT_THAT(findings, Not(IsEmpty())) << bad;
    EXPECT_THAT(findings.back().rule, HasSubstr("cannot be read as a count"))
        << bad;
    EXPECT_EQ(findings.back().new_text, bad);
    EXPECT_EQ(findings.back().line, 2);
  }
}

TEST(WeakensLists, ADuplicateTransactionCaseIsAFinding) {
  std::vector<WeakensFinding> findings = FindingsOfEdits(
      {Edit(kCounts, "unlink 4 4\n", "unlink 4 4\nunlink 1 1\n")});

  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].new_text, "unlink 1 1");
  EXPECT_THAT(findings[0].rule, HasSubstr("cannot be read as a count"));
}

TEST(WeakensLists, ACaseTurnedMalformedIsOneFindingNotTwo) {
  EXPECT_THAT(Loosened(kCounts, "unlink 4 4\n", "unlink 4\n"),
              ElementsAre("unlink"));
}

TEST(WeakensLists, AMalformedTransactionLineThatBecomesWellFormedIsFree) {
  EXPECT_THAT(Loosened(kCounts, "unlink 4\nbad bad bad\n", "unlink 4 4\n"),
              IsEmpty());
}

TEST(WeakensLists, ATransactionCountsFileAddedWholeIsNoFinding) {
  EXPECT_THAT(Loosened(kCounts, "", "unlink 4 4\ncreate 5 5\n"), IsEmpty());
}

TEST(WeakensLists, ATransactionCountsFileOfTheSameNameElsewhereIsNotRead) {
  EXPECT_THAT(Loosened("docs/transaction_counts.txt", "a 1 1\n", "a 9 9\n"),
              IsEmpty());
}

constexpr char kExpectedNumbers[] = "test/qemu/guest/cancel.expected";

TEST(WeakensLists, AGrownExpectedNumberIsAFindingNamingTheRow) {
  std::vector<WeakensFinding> findings =
      FindingsOfEdits({Edit(kExpectedNumbers,
                            "# header\nplain | ls-sigint-reads | count | 136\n"
                            "asan | ls-sigint-reads | count | 139\n",
                            "# header\nplain | ls-sigint-reads | count | 137\n"
                            "asan | ls-sigint-reads | count | 139\n")});

  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].kind, WeakensFindingKind::kLoosened);
  EXPECT_EQ(findings[0].name, "plain | ls-sigint-reads | count");
  EXPECT_EQ(findings[0].line, 2);
  EXPECT_EQ(findings[0].old_text, "plain | ls-sigint-reads | count | 136");
  EXPECT_EQ(findings[0].new_text, "plain | ls-sigint-reads | count | 137");
  EXPECT_THAT(findings[0].rule, HasSubstr("grown"));
}

TEST(WeakensLists, AShrunkOrUnchangedExpectedNumberIsNoFinding) {
  EXPECT_THAT(Loosened(kExpectedNumbers, "plain | a | ms | 100\n",
                       "plain | a | ms | 90\n"),
              IsEmpty());
  EXPECT_THAT(Loosened(kExpectedNumbers, "plain | a | ms | 100\n",
                       "# why\n\nplain | a | ms | 100\n"),
              IsEmpty());
}

TEST(WeakensLists, AnAddedExpectedRowForAStepOrABuildIsNoFinding) {
  EXPECT_THAT(Loosened(kExpectedNumbers, "plain | a | ms | 1\n",
                       "plain | a | ms | 1\nplain | b | ms | 9\n"
                       "asan | a | ms | 9\n"),
              IsEmpty());
  EXPECT_THAT(Loosened(kExpectedNumbers, "", "plain | a | ms | 1\n"),
              IsEmpty());
}

TEST(WeakensLists, ARemovedExpectedRowIsAFinding) {
  EXPECT_THAT(
      Loosened(kExpectedNumbers, "plain | a | ms | 1\nplain | b | ms | 2\n",
               "plain | a | ms | 1\n"),
      ElementsAre("plain | b | ms"));
}

TEST(WeakensLists, AChangedExpectedValueThatIsNoNumberIsAFinding) {
  EXPECT_THAT(Loosened(kExpectedNumbers, "plain | f | count | none\n",
                       "plain | f | count | 5\n"),
              ElementsAre("plain | f | count"));
  EXPECT_THAT(Loosened(kExpectedNumbers, "plain | f | count | 5\n",
                       "plain | f | count | none\n"),
              ElementsAre("plain | f | count"));
  EXPECT_THAT(Loosened(kExpectedNumbers, "plain | f | count | none\n",
                       "plain | f | count | gone\n"),
              ElementsAre("plain | f | count"));
  EXPECT_THAT(Loosened(kExpectedNumbers, "plain | f | count | none\n",
                       "plain | f | count | none\n"),
              IsEmpty());
}

TEST(WeakensLists, ALineOfAnExpectedNumbersFileThatIsNoRowIsNotRead) {
  EXPECT_THAT(Loosened(kExpectedNumbers, "plain | a | ms\nplain | b | ms | 1\n",
                       "plain | a | ms\nplain | b | ms | 1\n"),
              IsEmpty());
  EXPECT_THAT(Loosened(kExpectedNumbers, "plain | a | ms | 1 | 2\n", ""),
              IsEmpty());
}

TEST(WeakensLists, AnExpectedNumbersFileOfTheSameNameElsewhereIsNotRead) {
  EXPECT_THAT(Loosened("docs/cancel.expected", "plain | a | ms | 1\n",
                       "plain | a | ms | 9\n"),
              IsEmpty());
}

TEST(WeakensLists, TheReportNamesTheEntryAndTheRule) {
  ScriptedRunner runner =
      EditCommit({Edit(kIoBudgets, "//t:a reads 43\n", "//t:a reads 44\n")});
  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));

  std::string text = FormatWeakensReport(report);

  EXPECT_THAT(text, HasSubstr("loosened expectation at " +
                              std::string(kIoBudgets) + ":1: //t:a reads"));
  EXPECT_THAT(text, HasSubstr("a raised budget"));
  EXPECT_THAT(text, HasSubstr("\n    - //t:a reads 43\n"));
  EXPECT_THAT(text, HasSubstr("\n    + //t:a reads 44\n"));
}

// ---- The skip lists of the guest tests (weakens_skips.h) -------------------

constexpr char kQemuBuild[] = "test/qemu/BUILD.bazel";

// A BUILD file with the target `name` whose `attribute` is the text `value`.
std::string Target(std::string_view name, std::string_view attribute,
                   std::string_view value) {
  return absl::StrCat("qemu_test(\n    name = '", name,
                      "',\n    guest_script = 'guest/", name, ".sh',\n    ",
                      attribute, " = ", value, ",\n    size = 'small',\n)\n");
}

// The names of the findings the change of one BUILD file makes.
std::vector<std::string> SkipLoosened(const std::string &before,
                                      const std::string &after,
                                      const std::string &path = kQemuBuild) {
  std::vector<std::string> names;
  for (const WeakensFinding &finding :
       FindingsOfEdits({Edit(path, before, after)})) {
    EXPECT_EQ(finding.kind, WeakensFindingKind::kLoosened);
    EXPECT_EQ(finding.file, path);
    EXPECT_THAT(finding.rule, Not(IsEmpty()));
    names.push_back(finding.name);
  }
  return names;
}

TEST(WeakensSkips, AnAddedKeyIsAFinding) {
  std::vector<WeakensFinding> findings = FindingsOfEdits(
      {Edit(kQemuBuild, Target("t", "expected_skips", "{'a': 'no disk'}"),
            Target("t", "expected_skips",
                   "{\n        'a': 'no disk',\n        'b': 'no "
                   "btrfs',\n    }"))});

  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].kind, WeakensFindingKind::kLoosened);
  EXPECT_EQ(findings[0].file, kQemuBuild);
  EXPECT_THAT(findings[0].name, HasSubstr("t"));
  EXPECT_THAT(findings[0].name, HasSubstr("expected_skips"));
  EXPECT_THAT(findings[0].name, HasSubstr("b"));
  EXPECT_THAT(findings[0].new_text, HasSubstr("no btrfs"));
  EXPECT_THAT(findings[0].rule, HasSubstr("skip"));
}

TEST(WeakensSkips, AKeyAddedToAnEmptyDictIsAFinding) {
  EXPECT_THAT(SkipLoosened(Target("t", "expected_skips", "{}"),
                           Target("t", "expected_skips", "{'a': 'why'}")),
              ElementsAre(HasSubstr("a")));
}

TEST(WeakensSkips, AKeyAddedToAnAttributeThatWasAbsentIsAFinding) {
  EXPECT_THAT(SkipLoosened(Target("t", "size", "'small'"),
                           Target("t", "expected_skips", "{'a': 'why'}")),
              ElementsAre(HasSubstr("a")));
}

TEST(WeakensSkips, AnAddedByFstypeKeyIsAFinding) {
  std::string before =
      Target("m", "expected_skips_by_fstype", "{'btrfs': {'a': 'why'}}");
  std::string after =
      Target("m", "expected_skips_by_fstype",
             "{'btrfs': {'a': 'why', 'b': 'more'}, 'xfs': {'c': "
             "'x'}}");
  std::vector<std::string> names = SkipLoosened(before, after);
  ASSERT_EQ(names.size(), 2);
  EXPECT_THAT(names, Contains(AllOf(HasSubstr("btrfs"), HasSubstr("b"))));
  EXPECT_THAT(names, Contains(AllOf(HasSubstr("xfs"), HasSubstr("c"))));
  for (const std::string &name : names) {
    EXPECT_THAT(name, HasSubstr("expected_skips_by_fstype"));
  }
}

TEST(WeakensSkips, AnAddedByKernelKeyIsAFinding) {
  std::string before =
      Target("k", "expected_skips_by_kernel", "{'6_12': {'a': 'why'}}");
  std::string after =
      Target("k", "expected_skips_by_kernel",
             "{'6_12': {'a': 'why', 'b': 'more'}, 'latest': {'c': 'x'}}");
  std::vector<std::string> names = SkipLoosened(before, after);
  ASSERT_EQ(names.size(), 2);
  EXPECT_THAT(names, Contains(AllOf(HasSubstr("6_12"), HasSubstr("b"))));
  EXPECT_THAT(names, Contains(AllOf(HasSubstr("latest"), HasSubstr("c"))));
  for (const std::string &name : names) {
    EXPECT_THAT(name, HasSubstr("expected_skips_by_kernel"));
  }
}

TEST(WeakensSkips, AnAddedAsanKeyIsAFinding) {
  std::vector<std::string> names =
      SkipLoosened(Target("m", "expected_skips_asan", "{'a': 'why'}"),
                   Target("m", "expected_skips_asan",
                          "{'a': 'why', 'b': 'ASan: allocator'}"));
  ASSERT_EQ(names.size(), 1);
  EXPECT_THAT(names[0], HasSubstr("expected_skips_asan"));
  EXPECT_THAT(names[0], HasSubstr("b"));
}

TEST(WeakensSkips, AStrictEntryMadeMayPassIsAFinding) {
  std::vector<WeakensFinding> findings = FindingsOfEdits({Edit(
      kQemuBuild, Target("t", "expected_skips", "{'a': 'no device I/O'}"),
      Target("t", "expected_skips", "{'a': 'may pass: no device I/O'}"))});

  ASSERT_EQ(findings.size(), 1);
  EXPECT_THAT(findings[0].name, HasSubstr("a"));
  EXPECT_THAT(findings[0].rule, HasSubstr("may pass"));
  EXPECT_EQ(findings[0].old_text, "no device I/O");
  EXPECT_EQ(findings[0].new_text, "may pass: no device I/O");
}

TEST(WeakensSkips, TheMayPassMarkIsReadThroughConcatenation) {
  EXPECT_THAT(
      SkipLoosened(Target("t", "expected_skips",
                          "{'a': ('no ' +\n            'device')}"),
                   Target("t", "expected_skips",
                          "{'a': ('may pass: ' +\n            'no device')}")),
      ElementsAre(HasSubstr("a")));
}

TEST(WeakensSkips, AnAddedMayPassKeyIsAFinding) {
  EXPECT_THAT(
      SkipLoosened(Target("t", "expected_skips", "{}"),
                   Target("t", "expected_skips", "{'a': 'may pass: x'}")),
      ElementsAre(HasSubstr("a")));
}

TEST(WeakensSkips, ARemovedKeyIsFree) {
  EXPECT_THAT(
      SkipLoosened(Target("t", "expected_skips", "{'a': 'x', 'b': 'y'}"),
                   Target("t", "expected_skips", "{'a': 'x'}")),
      IsEmpty());
  EXPECT_THAT(SkipLoosened(Target("t", "expected_skips", "{'a': 'x'}"),
                           Target("t", "size", "'small'")),
              IsEmpty());
}

TEST(WeakensSkips, ARemovedTargetIsFree) {
  EXPECT_THAT(SkipLoosened(Target("t", "expected_skips", "{'a': 'x'}"), ""),
              IsEmpty());
}

TEST(WeakensSkips, AChangedReasonAloneIsFree) {
  EXPECT_THAT(SkipLoosened(Target("t", "expected_skips", "{'a': 'old'}"),
                           Target("t", "expected_skips", "{'a': 'new words'}")),
              IsEmpty());
  EXPECT_THAT(
      SkipLoosened(Target("t", "expected_skips", "{'a': 'may pass: old'}"),
                   Target("t", "expected_skips", "{'a': 'may pass: new'}")),
      IsEmpty());
}

TEST(WeakensSkips, AMayPassEntryMadeStrictIsFree) {
  EXPECT_THAT(
      SkipLoosened(Target("t", "expected_skips", "{'a': 'may pass: x'}"),
                   Target("t", "expected_skips", "{'a': 'x'}")),
      IsEmpty());
}

TEST(WeakensSkips, AReorderedOrReformattedDictIsFree) {
  EXPECT_THAT(
      SkipLoosened(Target("t", "expected_skips", "{'a': 'x', 'b': 'y'}"),
                   Target("t", "expected_skips",
                          "{\n        # a note, with 'expected_skips' in it\n"
                          "        'b': 'y',\n        'a': 'x',\n    }")),
      IsEmpty());
}

// A new guest test that ships with skips is a finding for each of its
// checks: nothing showed those checks running, and the skip is what the
// commit chose to allow.
TEST(WeakensSkips, ANewTargetWithASkipListIsAFinding) {
  std::string before = Target("t", "expected_skips", "{'a': 'x'}");
  std::string after =
      before + Target("u", "expected_skips", "{'c': 'x', 'd': 'y'}");
  std::vector<std::string> names = SkipLoosened(before, after);
  ASSERT_EQ(names.size(), 2);
  EXPECT_THAT(names, Contains(AllOf(HasSubstr("u"), HasSubstr("c"))));
  EXPECT_THAT(names, Contains(AllOf(HasSubstr("u"), HasSubstr("d"))));
}

TEST(WeakensSkips, ANewTargetWithoutSkipsIsFree) {
  std::string before = Target("t", "expected_skips", "{'a': 'x'}");
  EXPECT_THAT(SkipLoosened(before, before + Target("u", "size", "'small'")),
              IsEmpty());
  EXPECT_THAT(
      SkipLoosened(before, before + Target("u", "expected_skips", "{}")),
      IsEmpty());
}

TEST(WeakensSkips, AKeyIsJudgedPerTarget) {
  std::string t = Target("t", "expected_skips", "{'a': 'x'}");
  std::string u = Target("u", "expected_skips", "{'b': 'x'}");
  std::string u_with_a = Target("u", "expected_skips", "{'b': 'x', 'a': 'x'}");
  std::vector<std::string> names = SkipLoosened(t + u, t + u_with_a);
  ASSERT_EQ(names.size(), 1);
  EXPECT_THAT(names[0], HasSubstr("u"));
}

TEST(WeakensSkips, AComprehensionOfTargetsIsReadThroughItsConditional) {
  std::string before =
      "[qemu_test(\n    name = 'd_' + fstype,\n    expected_skips = {\n"
      "        'a': 'cow',\n    } if fstype == 'btrfs' else {},\n"
      ") for fstype in ['ext4', 'btrfs']]\n";
  std::string after =
      "[qemu_test(\n    name = 'd_' + fstype,\n    expected_skips = {\n"
      "        'a': 'cow',\n        'b': 'more',\n"
      "    } if fstype == 'btrfs' else {},\n"
      ") for fstype in ['ext4', 'btrfs']]\n";
  std::vector<std::string> names = SkipLoosened(before, after);
  ASSERT_EQ(names.size(), 1);
  EXPECT_THAT(names[0], HasSubstr("b"));
  EXPECT_THAT(SkipLoosened(before, before), IsEmpty());
}

TEST(WeakensSkips, ADictBuiltByAComprehensionCannotBeRead) {
  std::vector<WeakensFinding> findings = FindingsOfEdits(
      {Edit(kQemuBuild, Target("t", "expected_skips", "{'a': 'x'}"),
            Target("t", "expected_skips", "{c: 'why' for c in CHECKS}"))});
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].kind, WeakensFindingKind::kLoosened);
  EXPECT_THAT(findings[0].name, HasSubstr("cannot read the skip list of t"));
}

TEST(WeakensSkips, ANewTargetWithAListThatCannotBeReadHasNothingBefore) {
  std::vector<WeakensFinding> findings = FindingsOfEdits(
      {Edit(kQemuBuild, "", Target("t", "expected_skips", "SKIPS"))});
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].kind, WeakensFindingKind::kLoosened);
  EXPECT_THAT(findings[0].name, HasSubstr("cannot read the skip list of t"));
  EXPECT_EQ(findings[0].old_text, "");
  EXPECT_THAT(findings[0].new_text, HasSubstr("SKIPS"));
}

TEST(WeakensSkips, AVariableOrACallCannotBeRead) {
  EXPECT_THAT(SkipLoosened(Target("t", "expected_skips", "{}"),
                           Target("t", "expected_skips", "SKIPS")),
              ElementsAre(HasSubstr("cannot read the skip list of t")));
  EXPECT_THAT(SkipLoosened(Target("t", "expected_skips", "{}"),
                           Target("t", "expected_skips", "{'a': 'x'} | EXTRA")),
              ElementsAre(HasSubstr("cannot read the skip list of t")));
  EXPECT_THAT(SkipLoosened(Target("t", "expected_skips", "{}"),
                           Target("t", "expected_skips", "spec.get('s', {})")),
              ElementsAre(HasSubstr("cannot read the skip list of t")));
}

TEST(WeakensSkips, AReasonThatIsNotALiteralCannotBeRead) {
  EXPECT_THAT(
      SkipLoosened(Target("t", "expected_skips", "{}"),
                   Target("t", "expected_skips", "{'a': MAY_PASS + 'x'}")),
      ElementsAre(HasSubstr("cannot read the skip list of t")));
}

TEST(WeakensSkips, AnUnreadableListThatDidNotChangeIsFree) {
  std::string unread = Target("t", "expected_skips", "SKIPS") +
                       Target("u", "expected_skips", "{'a': 'x'}");
  EXPECT_THAT(SkipLoosened(unread, unread + Target("v", "size", "'small'")),
              IsEmpty());
}

TEST(WeakensSkips, ANamelessDictIsKeyedByTheKeyItIsStoredUnder) {
  std::string before =
      "SPECS = {\n    'create': dict(\n        size = 'small',\n"
      "        expected_skips = {'a': 'x'},\n    ),\n}\n";
  std::string after =
      "SPECS = {\n    'create': dict(\n        size = 'small',\n"
      "        expected_skips = {'a': 'x', 'b': 'y'},\n    ),\n}\n";
  std::vector<std::string> names = SkipLoosened(before, after);
  ASSERT_EQ(names.size(), 1);
  EXPECT_THAT(names[0], HasSubstr("create"));
  EXPECT_THAT(names[0], HasSubstr("b"));
}

TEST(WeakensSkips, ABzlFileIsRead) {
  EXPECT_THAT(SkipLoosened(Target("t", "expected_skips", "{}"),
                           Target("t", "expected_skips", "{'a': 'x'}"),
                           "test/qemu/suites.bzl"),
              ElementsAre(HasSubstr("a")));
}

TEST(WeakensSkips, ADefaultInADefSignatureIsNotATarget) {
  std::string def =
      "def qemu_test(name, expected_skips = {}, **kwargs):\n    pass\n";
  EXPECT_THAT(
      SkipLoosened(def, "# a comment\n" + def, "test/qemu/qemu_test.bzl"),
      IsEmpty());
}

TEST(WeakensSkips, ABracketInAStringDoesNotEndTheDict) {
  EXPECT_THAT(
      SkipLoosened(
          Target("t", "expected_skips", "{'a': 'closes } early )'}"),
          Target("t", "expected_skips", "{'a': 'closes } early )', 'b': 'x'}")),
      ElementsAre(HasSubstr("b")));
}

TEST(WeakensSkips, TheUnreadableListsAreCounted) {
  EXPECT_EQ(UnreadableSkipLists(Target("t", "expected_skips", "{'a': 'x'}") +
                                Target("u", "expected_skips", "SKIPS") +
                                Target("v", "expected_skips_asan", "f()")),
            2);
}

// ---- The wiring of a BUILD target (weakens_build.h) -------------------------

// A test target whose `deps`, `srcs`, `tags`, `copts` and `args` the cases
// below change; the line numbers in their hunks are this text's.
constexpr char kTargetBefore[] =
    "qemu_cc_test(\n"
    "    name = 't',\n"
    "    deps = [\n"
    "        '@a',\n"
    "    ],\n"
    "    srcs = ['a.cc', 'b.cc'],\n"
    "    tags = ['x'],\n"
    "    copts = ['-O2'],\n"
    "    args = [\n"
    "        '--n=1',\n"
    "    ],\n"
    ")\n";

// The findings of the commit that changes the target to `after`, whose
// `git diff -U0` is `hunks` (lines of `@@` headers, `-` and `+` lines).
std::vector<WeakensFinding> BuildChange(const std::string &after,
                                        const std::string &hunks) {
  std::string diff =
      "diff --git a/t/BUILD.bazel b/t/BUILD.bazel\n"
      "--- a/t/BUILD.bazel\n"
      "+++ b/t/BUILD.bazel\n" +
      hunks;
  ScriptedRunner runner = TwoCommits(diff, "1.1: change\n");
  runner.answers[ShowFile(true, "t/BUILD.bazel")] = Exit(0, kTargetBefore);
  runner.answers[ShowFile(false, "t/BUILD.bazel")] = Exit(0, after);
  absl::StatusOr<WeakensReport> report = CheckWeakens(runner, MakeOptions());
  EXPECT_TRUE(report.ok()) << report.status();
  if (!report.ok() || report->commits.empty()) return {};
  return report->commits[0].findings;
}

std::string TargetWith(std::string_view from, std::string_view to) {
  return absl::StrReplaceAll(kTargetBefore, {{from, to}});
}

TEST(WeakensBuild, ADepSwappedForAnotherIsNoFinding) {
  EXPECT_THAT(BuildChange(TargetWith("'@a'", "':env'"),
                          "@@ -4 +4 @@\n-        '@a',\n+        ':env',\n"),
              IsEmpty());
}

TEST(WeakensBuild, ADepAddedOrDroppedIsNoFinding) {
  EXPECT_THAT(BuildChange(TargetWith("        '@a',\n",
                                     "        '@a',\n        ':env',\n"),
                          "@@ -4,0 +5 @@\n+        ':env',\n"),
              IsEmpty());
  EXPECT_THAT(BuildChange(TargetWith("        '@a',\n", ""),
                          "@@ -4 +3,0 @@\n-        '@a',\n"),
              IsEmpty());
}

TEST(WeakensBuild, ASrcsOrDataElementRemovedIsAFinding) {
  std::vector<WeakensFinding> findings =
      BuildChange(TargetWith("['a.cc', 'b.cc']", "['a.cc']"),
                  "@@ -6 +6 @@\n-    srcs = ['a.cc', 'b.cc'],\n+    srcs = "
                  "['a.cc'],\n");
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].kind, WeakensFindingKind::kChangedValue);
  EXPECT_EQ(findings[0].file, "t/BUILD.bazel");
}

TEST(WeakensBuild, ASrcsElementAddedIsNoFinding) {
  EXPECT_THAT(
      BuildChange(TargetWith("['a.cc', 'b.cc']", "['a.cc', 'b.cc', 'c.cc']"),
                  "@@ -6 +6 @@\n-    srcs = ['a.cc', 'b.cc'],\n"
                  "+    srcs = ['a.cc', 'b.cc', 'c.cc'],\n"),
      IsEmpty());
}

// The findings of the commit that changes a BUILD file from `before` to
// `after`, whose `git diff -U0` is `hunks`.
std::vector<WeakensFinding> SuiteChange(const std::string &before,
                                        const std::string &after,
                                        const std::string &hunks) {
  std::string diff =
      "diff --git a/t/BUILD.bazel b/t/BUILD.bazel\n"
      "--- a/t/BUILD.bazel\n"
      "+++ b/t/BUILD.bazel\n" +
      hunks;
  ScriptedRunner runner = TwoCommits(diff, "1.1: change\n");
  runner.answers[ShowFile(true, "t/BUILD.bazel")] = Exit(0, before);
  runner.answers[ShowFile(false, "t/BUILD.bazel")] = Exit(0, after);
  absl::StatusOr<WeakensReport> report = CheckWeakens(runner, MakeOptions());
  EXPECT_TRUE(report.ok()) << report.status();
  if (!report.ok() || report->commits.empty()) return {};
  return report->commits[0].findings;
}

constexpr char kSuiteOne[] =
    "test_suite(\n"
    "    name = 'daily',\n"
    "    tests = [\n"
    "        ':a_test',\n"
    "    ],\n"
    ")\n";
constexpr char kSuiteTwo[] =
    "test_suite(\n"
    "    name = 'daily',\n"
    "    tests = [\n"
    "        ':a_test',\n"
    "        ':b_test',\n"
    "    ],\n"
    ")\n";
constexpr char kSuiteSwapped[] =
    "test_suite(\n"
    "    name = 'daily',\n"
    "    tests = [\n"
    "        ':b_test',\n"
    "        ':a_test',\n"
    "    ],\n"
    ")\n";

TEST(WeakensBuild, AnEntryRemovedFromATestSuiteIsAFinding) {
  std::vector<WeakensFinding> findings =
      SuiteChange(kSuiteTwo, kSuiteOne, "@@ -5 +4,0 @@\n-        ':b_test',\n");
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].kind, WeakensFindingKind::kChangedValue);
  EXPECT_EQ(findings[0].file, "t/BUILD.bazel");
}

// `t ==` starts a comparison, not an attribute: the line is still of `tests`.
TEST(WeakensBuild, AComparisonRemovedFromATestSuiteIsAFinding) {
  constexpr char kBefore[] =
      "test_suite(\n"
      "    name = 'daily',\n"
      "    tests = [\n"
      "        t for t in ALL if\n"
      "        t == ':b_test' or\n"
      "        t == ':a_test'\n"
      "    ],\n"
      ")\n";
  std::vector<WeakensFinding> findings = SuiteChange(
      kBefore,
      absl::StrReplaceAll(kBefore, {{"        t == ':b_test' or\n", ""}}),
      "@@ -5 +4,0 @@\n-        t == ':b_test' or\n");
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].kind, WeakensFindingKind::kChangedValue);
  EXPECT_EQ(findings[0].file, "t/BUILD.bazel");
}

TEST(WeakensBuild, AnEntryAddedToATestSuiteIsNoFinding) {
  EXPECT_THAT(
      SuiteChange(kSuiteOne, kSuiteTwo, "@@ -4,0 +5 @@\n+        ':b_test',\n"),
      IsEmpty());
}

TEST(WeakensBuild, AReorderedTestSuiteIsNoFinding) {
  EXPECT_THAT(SuiteChange(kSuiteTwo, kSuiteSwapped,
                          "@@ -4,2 +4,2 @@\n-        ':a_test',\n"
                          "-        ':b_test',\n+        ':b_test',\n"
                          "+        ':a_test',\n"),
              IsEmpty());
}

constexpr char kDailyOne[] =
    "daily_manual_tests_suite(\n"
    "    name = 'daily',\n"
    "    not_daily = {\n"
    "        'a_test': 'why',\n"
    "    },\n"
    ")\n";
constexpr char kDailyTwo[] =
    "daily_manual_tests_suite(\n"
    "    name = 'daily',\n"
    "    not_daily = {\n"
    "        'a_test': 'why',\n"
    "        'b_test': 'why',\n"
    "    },\n"
    ")\n";
constexpr char kDailySwapped[] =
    "daily_manual_tests_suite(\n"
    "    name = 'daily',\n"
    "    not_daily = {\n"
    "        'b_test': 'why',\n"
    "        'a_test': 'why',\n"
    "    },\n"
    ")\n";

TEST(WeakensBuild, ANameAddedToNotDailyIsAFinding) {
  std::vector<WeakensFinding> findings = SuiteChange(
      kDailyOne, kDailyTwo, "@@ -4,0 +5 @@\n+        'b_test': 'why',\n");
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].kind, WeakensFindingKind::kChangedValue);
  EXPECT_EQ(findings[0].file, "t/BUILD.bazel");
}

TEST(WeakensBuild, ANameRemovedFromNotDailyIsNoFinding) {
  EXPECT_THAT(SuiteChange(kDailyTwo, kDailyOne,
                          "@@ -5 +4,0 @@\n-        'b_test': 'why',\n"),
              IsEmpty());
}

TEST(WeakensBuild, ANotDailyNameMovedIsNoFinding) {
  EXPECT_THAT(SuiteChange(kDailyTwo, kDailySwapped,
                          "@@ -4,2 +4,2 @@\n-        'a_test': 'why',\n"
                          "-        'b_test': 'why',\n"
                          "+        'b_test': 'why',\n"
                          "+        'a_test': 'why',\n"),
              IsEmpty());
}

// Only the `tests` of a `test_suite` and the `not_daily` of a
// `daily_manual_tests_suite` are schedules: another attribute of either is
// not judged.
TEST(WeakensBuild, AnotherAttributeOfASuiteIsNoFinding) {
  constexpr char kHunk[] =
      "@@ -2 +2 @@\n-    name = 'daily',\n+    name = 'nightly',\n";
  for (const std::string &before :
       {std::string(kSuiteOne), std::string(kDailyOne)}) {
    EXPECT_THAT(
        SuiteChange(before,
                    absl::StrReplaceAll(before, {{"'daily'", "'nightly'"}}),
                    kHunk),
        IsEmpty());
  }
}

// Of a `not_daily` entry only its key is a name: a line that continues a
// reason is not.
TEST(WeakensBuild, AReasonLineAddedToNotDailyIsNoFinding) {
  EXPECT_THAT(SuiteChange("daily_manual_tests_suite(\n"
                          "    name = 'daily',\n"
                          "    not_daily = {\n"
                          "        'a_test': 'one '\n"
                          "                  'three',\n"
                          "    },\n"
                          ")\n",
                          "daily_manual_tests_suite(\n"
                          "    name = 'daily',\n"
                          "    not_daily = {\n"
                          "        'a_test': 'one '\n"
                          "                  'two '\n"
                          "                  'three',\n"
                          "    },\n"
                          ")\n",
                          "@@ -4,0 +5 @@\n+                  'two '\n"),
              IsEmpty());
}

// ---- A literal cancels only within its own target and attribute -------------

// Two test targets, `a` then `b`, each with `tags` and `data` as given; the
// line numbers in the hunks of the cases below are this text's.
std::string TwoTests(std::string_view a_tags, std::string_view a_data,
                     std::string_view b_tags, std::string_view b_data) {
  return absl::StrCat("cc_test(\n    name = 'a',\n", a_tags, a_data,
                      ")\ncc_test(\n    name = 'b',\n", b_tags, b_data, ")\n");
}

constexpr char kTagsX[] = "    tags = ['x'],\n";
constexpr char kTagsManual[] = "    tags = ['x', 'manual'],\n";
constexpr char kNoData[] = "";
constexpr char kDataF[] = "    data = [\n        'f.txt',\n    ],\n";
constexpr char kDataG[] = "    data = [\n        'g.txt',\n    ],\n";
constexpr char kDataGF[] =
    "    data = [\n        'g.txt',\n        'f.txt',\n    ],\n";
constexpr char kDataFG[] =
    "    data = [\n        'f.txt',\n        'g.txt',\n    ],\n";
constexpr char kDataGFSwapped[] =
    "    data = [\n        'g.txt',\n        'f.txt',\n    ],\n";
constexpr char kDataEmpty[] = "    data = [\n    ],\n";

TEST(WeakensBuild, ATagMovedToAnotherTestIsAFinding) {
  std::vector<WeakensFinding> findings = SuiteChange(
      TwoTests(kTagsManual, kNoData, kTagsX, kNoData),
      TwoTests(kTagsX, kNoData, kTagsManual, kNoData),
      "@@ -3 +3 @@\n-    tags = ['x', 'manual'],\n+    tags = ['x'],\n"
      "@@ -7 +7 @@\n-    tags = ['x'],\n+    tags = ['x', 'manual'],\n");
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].kind, WeakensFindingKind::kChangedValue);
  EXPECT_EQ(findings[0].file, "t/BUILD.bazel");
  EXPECT_EQ(findings[0].line, 7);
  EXPECT_EQ(findings[0].old_text, "");
  EXPECT_EQ(findings[0].new_text, "    tags = ['x', 'manual'],");
}

TEST(WeakensBuild, ADataFileMovedToAnotherTestIsAFinding) {
  std::vector<WeakensFinding> findings = SuiteChange(
      TwoTests(kTagsX, kDataF, kTagsX, kDataG),
      TwoTests(kTagsX, kDataEmpty, kTagsX, kDataGF),
      "@@ -5 +4,0 @@\n-        'f.txt',\n@@ -12,0 +12 @@\n+        'f.txt',\n");
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].kind, WeakensFindingKind::kChangedValue);
  EXPECT_EQ(findings[0].file, "t/BUILD.bazel");
  EXPECT_EQ(findings[0].line, 5);
  EXPECT_EQ(findings[0].old_text, "        'f.txt',");
  EXPECT_EQ(findings[0].new_text, "");
}

TEST(WeakensBuild, ADataFileReorderedOrRewrappedInOneTestIsNoFinding) {
  EXPECT_THAT(
      SuiteChange(TwoTests(kTagsX, kDataFG, kTagsX, kNoData),
                  TwoTests(kTagsX, kDataGFSwapped, kTagsX, kNoData),
                  "@@ -5,2 +5,2 @@\n-        'f.txt',\n-        'g.txt',\n"
                  "+        'g.txt',\n+        'f.txt',\n"),
      IsEmpty());
  EXPECT_THAT(
      SuiteChange(
          TwoTests(kTagsX, "    data = ['f.txt', 'g.txt'],\n", kTagsX, kNoData),
          TwoTests(kTagsX, kDataFG, kTagsX, kNoData),
          "@@ -4 +4,4 @@\n-    data = ['f.txt', 'g.txt'],\n"
          "+    data = [\n+        'f.txt',\n+        'g.txt',\n"
          "+    ],\n"),
      IsEmpty());
}

TEST(WeakensBuild, ATagAddedAloneOrADataFileRemovedAloneIsAFinding) {
  std::vector<WeakensFinding> added = SuiteChange(
      TwoTests(kTagsX, kNoData, kTagsX, kNoData),
      TwoTests(kTagsX, kNoData, kTagsManual, kNoData),
      "@@ -7 +7 @@\n-    tags = ['x'],\n+    tags = ['x', 'manual'],\n");
  ASSERT_EQ(added.size(), 1);
  EXPECT_EQ(added[0].line, 7);
  EXPECT_EQ(added[0].new_text, "    tags = ['x', 'manual'],");
  std::vector<WeakensFinding> removed =
      SuiteChange(TwoTests(kTagsX, kDataF, kTagsX, kNoData),
                  TwoTests(kTagsX, kDataEmpty, kTagsX, kNoData),
                  "@@ -5 +4,0 @@\n-        'f.txt',\n");
  ASSERT_EQ(removed.size(), 1);
  EXPECT_EQ(removed[0].line, 5);
  EXPECT_EQ(removed[0].old_text, "        'f.txt',");
}

// The same two cases for a target made by a comprehension, in the two shapes
// of the tree: the `[` alone on a line, and `[cc_test(`. Such a call is not
// judged like any target: a reorder in it is no finding.
std::string Alone(std::string_view data) {
  return absl::StrCat("[\n    cc_test(\n        name = 'a_' + f,\n", data,
                      "    )\n    for f in ['x']\n]\n");
}

std::string Joined(std::string_view data) {
  return absl::StrCat("[cc_test(\n    name = 'a_' + f,\n", data,
                      ") for f in ['x']]\n");
}

constexpr char kAloneFG[] =
    "        data = [\n            'f.txt',\n            'g.txt',\n        "
    "],\n";
constexpr char kAloneGF[] =
    "        data = [\n            'g.txt',\n            'f.txt',\n        "
    "],\n";

TEST(WeakensBuild, AReorderInAComprehensionTargetIsNoFinding) {
  EXPECT_THAT(SuiteChange(Alone(kAloneFG), Alone(kAloneGF),
                          "@@ -5,2 +5,2 @@\n-            'f.txt',\n"
                          "-            'g.txt',\n+            'g.txt',\n"
                          "+            'f.txt',\n"),
              IsEmpty());
  EXPECT_THAT(SuiteChange(Joined(kDataFG), Joined(kDataGFSwapped),
                          "@@ -4,2 +4,2 @@\n-        'f.txt',\n"
                          "-        'g.txt',\n+        'g.txt',\n"
                          "+        'f.txt',\n"),
              IsEmpty());
}

constexpr char kAloneG[] =
    "        data = [\n            'g.txt',\n        ],\n";
constexpr char kOtherB[] =
    "cc_test(\n    name = 'b',\n    data = [\n        'h.txt',\n    ],\n)\n";
constexpr char kOtherBWithF[] =
    "cc_test(\n    name = 'b',\n    data = [\n        'h.txt',\n"
    "        'f.txt',\n    ],\n)\n";

TEST(WeakensBuild, ATagAddedToAComprehensionTargetIsAFinding) {
  std::vector<WeakensFinding> alone =
      SuiteChange(Alone("        tags = ['x'],\n"),
                  Alone("        tags = ['x', 'manual'],\n"),
                  "@@ -4 +4 @@\n-        tags = ['x'],\n+        tags = ['x', "
                  "'manual'],\n");
  ASSERT_EQ(alone.size(), 1);
  EXPECT_EQ(alone[0].kind, WeakensFindingKind::kChangedValue);
  EXPECT_EQ(alone[0].file, "t/BUILD.bazel");
  EXPECT_EQ(alone[0].line, 4);
  EXPECT_EQ(alone[0].old_text, "");
  EXPECT_EQ(alone[0].new_text, "        tags = ['x', 'manual'],");
  std::vector<WeakensFinding> joined = SuiteChange(
      Joined("    tags = ['x'],\n"), Joined("    tags = ['x', 'manual'],\n"),
      "@@ -3 +3 @@\n-    tags = ['x'],\n+    tags = ['x', 'manual'],\n");
  ASSERT_EQ(joined.size(), 1);
  EXPECT_EQ(joined[0].line, 3);
  EXPECT_EQ(joined[0].old_text, "");
  EXPECT_EQ(joined[0].new_text, "    tags = ['x', 'manual'],");
}

// What is judged of a tag built in the call, as test/qemu/BUILD.bazel's
// stress_random_test does: every literal on the `tags` line is a tag (the
// one of the condition too), and one that is not paired is a finding.
TEST(WeakensBuild, ATagBuiltInAConditionalOfAComprehensionIsJudged) {
  std::vector<WeakensFinding> findings = SuiteChange(
      Joined("    tags = ['manual'],\n"),
      Joined("    tags = ['manual'] + (['no-remote-exec'] if f == 'e' else "
             "[]),\n"),
      "@@ -3 +3 @@\n-    tags = ['manual'],\n"
      "+    tags = ['manual'] + (['no-remote-exec'] if f == 'e' else []),\n");
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].line, 3);
  EXPECT_EQ(
      findings[0].new_text,
      "    tags = ['manual'] + (['no-remote-exec'] if f == 'e' else []),");
}

TEST(WeakensBuild, ADataFileRemovedFromAComprehensionTargetIsAFinding) {
  std::vector<WeakensFinding> alone =
      SuiteChange(Alone(kAloneFG), Alone(kAloneG),
                  "@@ -5 +4,0 @@\n-            'f.txt',\n");
  ASSERT_EQ(alone.size(), 1);
  EXPECT_EQ(alone[0].line, 5);
  EXPECT_EQ(alone[0].old_text, "            'f.txt',");
  EXPECT_EQ(alone[0].new_text, "");
  std::vector<WeakensFinding> joined = SuiteChange(
      Joined(kDataFG), Joined(kDataG), "@@ -4 +3,0 @@\n-        'f.txt',\n");
  ASSERT_EQ(joined.size(), 1);
  EXPECT_EQ(joined[0].line, 4);
  EXPECT_EQ(joined[0].old_text, "        'f.txt',");
}

TEST(WeakensBuild, ADataFileMovedOutOfAComprehensionTargetIsAFinding) {
  std::vector<WeakensFinding> alone =
      SuiteChange(Alone(kAloneFG) + kOtherB, Alone(kAloneG) + kOtherBWithF,
                  "@@ -5 +4,0 @@\n-            'f.txt',\n@@ -14,0 +14 @@\n+    "
                  "    'f.txt',\n");
  ASSERT_EQ(alone.size(), 1);
  EXPECT_EQ(alone[0].line, 5);
  EXPECT_EQ(alone[0].old_text, "            'f.txt',");
  std::vector<WeakensFinding> joined = SuiteChange(
      Joined(kDataFG) + kOtherB, Joined(kDataG) + kOtherBWithF,
      "@@ -4 +3,0 @@\n-        'f.txt',\n@@ -11,0 +11 @@\n+        'f.txt',\n");
  ASSERT_EQ(joined.size(), 1);
  EXPECT_EQ(joined[0].line, 4);
  EXPECT_EQ(joined[0].old_text, "        'f.txt',");
}

// A comprehension with the name expression `name`, and `data` lines.
std::string Comp(std::string_view name, std::string_view data) {
  return absl::StrCat("[cc_test(\n    name = ", name, ",\n", data,
                      ") for f in ['x']]\n");
}

// Two comprehensions whose names differ only in the variable are two targets:
// a data file moved from one to the other is a finding.
TEST(WeakensBuild, ADataFileMovedBetweenComprehensionsIsAFinding) {
  std::vector<WeakensFinding> findings = SuiteChange(
      Comp("'a_' + f", kDataFG) + Comp("'a_' + g", kDataG),
      Comp("'a_' + f", kDataG) + Comp("'a_' + g", kDataGF),
      "@@ -4 +3,0 @@\n-        'f.txt',\n@@ -11,0 +11 @@\n+        'f.txt',\n");
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].line, 4);
  EXPECT_EQ(findings[0].old_text, "        'f.txt',");
  EXPECT_EQ(findings[0].new_text, "");
}

// A closing bracket with nothing open above it closes nothing: the target
// below it is read as it stands.
TEST(WeakensBuild, AClosingBracketWithNoOpenerHidesNoFinding) {
  std::vector<WeakensFinding> findings =
      SuiteChange(absl::StrCat(")\n", Comp("'a_' + f", kDataFG)),
                  absl::StrCat(")\n", Comp("'a_' + f", kDataG)),
                  "@@ -5 +4,0 @@\n-        'f.txt',\n");
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].line, 5);
  EXPECT_EQ(findings[0].old_text, "        'f.txt',");
}

// A reorder stays free, and so does a name respaced or re-quoted.
TEST(WeakensBuild, AReorderInAComprehensionWithARespacedNameIsNoFinding) {
  EXPECT_THAT(
      SuiteChange(Comp("'a_' + f", kDataFG), Comp("\"a_\"+f", kDataGFSwapped),
                  "@@ -2 +2 @@\n-    name = 'a_' + f,\n"
                  "+    name = \"a_\"+f,\n"
                  "@@ -4,2 +4,2 @@\n-        'f.txt',\n"
                  "-        'g.txt',\n+        'g.txt',\n"
                  "+        'f.txt',\n"),
      IsEmpty());
}

// A comma inside the brackets of the name expression does not end it: two
// comprehensions that differ only after it are two targets.
TEST(WeakensBuild, ACommaInBracketsOfTheNameDoesNotCutTheKey) {
  std::vector<WeakensFinding> findings = SuiteChange(
      Comp("'a_%s_%s' % (f, g)", kDataFG) + Comp("'a_%s_%s' % (f, h)", kDataG),
      Comp("'a_%s_%s' % (f, g)", kDataG) + Comp("'a_%s_%s' % (f, h)", kDataGF),
      "@@ -4 +3,0 @@\n-        'f.txt',\n@@ -11,0 +11 @@\n+        'f.txt',\n");
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].line, 4);
  EXPECT_EQ(findings[0].old_text, "        'f.txt',");
  EXPECT_EQ(findings[0].new_text, "");
}

// A name that is the last thing of its line, with no comma, is a key too: a
// reorder in its target is free.
TEST(WeakensBuild, ANameWithNoTrailingCommaStillKeysItsTarget) {
  EXPECT_THAT(
      SuiteChange("cc_test(\n    data = [\n        'f.txt',\n        'g.txt',\n"
                  "    ],\n    name = 'a'\n)\n",
                  "cc_test(\n    data = [\n        'g.txt',\n        'f.txt',\n"
                  "    ],\n    name = 'a'\n)\n",
                  "@@ -3,2 +3,2 @@\n-        'f.txt',\n-        'g.txt',\n"
                  "+        'g.txt',\n+        'f.txt',\n"),
      IsEmpty());
}

// A name respelled is the same target: a tag added in the same change is
// still a finding.
TEST(WeakensBuild, ATagAddedWhileTheNameExpressionIsRespelledIsAFinding) {
  std::vector<WeakensFinding> findings = SuiteChange(
      "[cc_test(\n    name = 'a_%s_test' % f,\n    tags = ['x'],\n"
      ") for f in ['x']]\n",
      "[cc_test(\n    name = 'a_%s_test' % fs,\n    tags = ['x', 'manual'],\n"
      ") for fs in ['x']]\n",
      "@@ -2,3 +2,3 @@\n-    name = 'a_%s_test' % f,\n-    tags = ['x'],\n"
      "-) for f in ['x']]\n+    name = 'a_%s_test' % fs,\n"
      "+    tags = ['x', 'manual'],\n+) for fs in ['x']]\n");
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].line, 3);
  EXPECT_EQ(findings[0].old_text, "");
  EXPECT_EQ(findings[0].new_text, "    tags = ['x', 'manual'],");
}

// Another attribute on the name's line is not part of the name.
TEST(WeakensBuild, ATagAddedWhileTheNameLineIsSplitIsAFinding) {
  std::vector<WeakensFinding> findings = SuiteChange(
      "cc_test(\n    name = 'a', size = 'small',\n    tags = ['x'],\n)\n",
      "cc_test(\n    name = 'a',\n    size = 'small',\n"
      "    tags = ['x', 'manual'],\n)\n",
      "@@ -2 +2,2 @@\n-    name = 'a', size = 'small',\n+    name = 'a',\n"
      "+    size = 'small',\n@@ -3 +4 @@\n-    tags = ['x'],\n"
      "+    tags = ['x', 'manual'],\n");
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].line, 4);
  EXPECT_EQ(findings[0].new_text, "    tags = ['x', 'manual'],");
}

// A changed line in no call has no target: it is judged by nothing.
TEST(WeakensBuild, AChangedLineInNoCallIsNoFinding) {
  EXPECT_THAT(SuiteChange("X = ['a']\n", "X = ['a', 'b']\n",
                          "@@ -1 +1 @@\n-X = ['a']\n+X = ['a', 'b']\n"),
              IsEmpty());
}

// The call that is the target is the outermost, not a `glob(` in an attribute.
TEST(WeakensBuild, AReorderInAGlobOfATargetIsNoFinding) {
  std::string before =
      "cc_test(\n    name = 'a',\n    data = glob([\n        'f/*',\n"
      "        'g/*',\n    ]),\n)\n";
  std::string after =
      "cc_test(\n    name = 'a',\n    data = glob([\n        'g/*',\n"
      "        'f/*',\n    ]),\n)\n";
  EXPECT_THAT(SuiteChange(before, after,
                          "@@ -4,2 +4,2 @@\n-        'f/*',\n-        'g/*',\n"
                          "+        'g/*',\n+        'f/*',\n"),
              IsEmpty());
}

// A call whose name is not a literal has no key: what it drops is a finding
// even when the same literal is added back in it.
TEST(WeakensBuild, ACallWithNoNameLiteralPairsNothing) {
  std::string before =
      "foo_test(\n    name = NAME,\n    data = [\n        'f.txt',\n"
      "        'g.txt',\n    ],\n)\n";
  std::string after =
      "foo_test(\n    name = NAME,\n    data = [\n        'g.txt',\n"
      "        'f.txt',\n    ],\n)\n";
  EXPECT_THAT(
      SuiteChange(before, after,
                  "@@ -4,2 +4,2 @@\n-        'f.txt',\n-        'g.txt',\n"
                  "+        'g.txt',\n+        'f.txt',\n"),
      SizeIs(2));
}

TEST(WeakensBuild, AnArgumentValueChangedIsAFinding) {
  EXPECT_THAT(BuildChange(TargetWith("--n=1", "--n=2"),
                          "@@ -10 +10 @@\n-        '--n=1',\n"
                          "+        '--n=2',\n"),
              SizeIs(1));
}

TEST(WeakensBuild, ATagThatTakesTheTestOutOfTheGateIsAFinding) {
  EXPECT_THAT(BuildChange(TargetWith("['x']", "['x', 'manual']"),
                          "@@ -7 +7 @@\n-    tags = ['x'],\n"
                          "+    tags = ['x', 'manual'],\n"),
              SizeIs(1));
}

TEST(WeakensBuild, AnArgsElementOrEnvEntryOrAnyCoptAddedIsAFinding) {
  EXPECT_THAT(BuildChange(TargetWith("--n=1',\n", "--n=1',\n        '--f',\n"),
                          "@@ -10,0 +11 @@\n+        '--f',\n"),
              SizeIs(1));
  EXPECT_THAT(
      BuildChange(TargetWith("    args", "    env = {'A': 'b'},\n    args"),
                  "@@ -8,0 +9 @@\n+    env = {'A': 'b'},\n"),
      SizeIs(1));
  EXPECT_THAT(BuildChange(TargetWith("['-O2']", "['-O2', '-Wall']"),
                          "@@ -8 +8 @@\n-    copts = ['-O2'],\n"
                          "+    copts = ['-O2', '-Wall'],\n"),
              SizeIs(1));
}

// A new test target is no weakening, whatever its tags, args or env: there
// was no test to weaken. A tag added to an existing target still is.
TEST(WeakensBuild, TheAttributesOfANewTargetAreNoFinding) {
  constexpr char kNew[] =
      "\n"
      "cc_test(\n"
      "    name = 'u',\n"
      "    tags = ['manual'],\n"
      "    env = {\n"
      "        'A': 'b',\n"
      "    },\n"
      ")\n";
  constexpr char kPlus[] =
      "+\n"
      "+cc_test(\n"
      "+    name = 'u',\n"
      "+    tags = ['manual'],\n"
      "+    env = {\n"
      "+        'A': 'b',\n"
      "+    },\n"
      "+)\n";
  EXPECT_THAT(BuildChange(absl::StrCat(kTargetBefore, kNew),
                          absl::StrCat("@@ -12,0 +13,8 @@\n", kPlus)),
              IsEmpty());
  EXPECT_THAT(
      BuildChange(
          TargetWith("    args", "    env = {'A': 'b'},\n    args") + kNew,
          absl::StrCat("@@ -8,0 +9 @@\n+    env = {'A': 'b'},\n",
                       "@@ -12,0 +14,8 @@\n", kPlus)),
      SizeIs(1));
  // A call with no name of its own is judged: the name of the new target
  // after it is not its name.
  EXPECT_THAT(BuildChange(absl::StrCat(
                              kTargetBefore,
                              "\nfoo_test(\n    tags = ['manual'],\n)\n", kNew),
                          absl::StrCat("@@ -12,0 +13,12 @@\n+\n+foo_test(\n",
                                       "+    tags = ['manual'],\n+)\n", kPlus)),
              SizeIs(1));
}

// A name that is not a literal names no call: a new call with one is judged,
// and an old call with one is not the name of the new target.
TEST(WeakensBuild, ANameThatIsNotALiteralIsNoName) {
  EXPECT_THAT(SuiteChange("foo_test(\n    name = NAME,\n)\n",
                          "foo_test(\n    name = NAME,\n)\n\ncc_test(\n"
                          "    name = NAME,\n    tags = ['manual'],\n)\n",
                          "@@ -3,0 +4,5 @@\n+\n+cc_test(\n+    name = NAME,\n"
                          "+    tags = ['manual'],\n+)\n"),
              SizeIs(1));
  EXPECT_THAT(SuiteChange("foo_test(\n    name = NAME,\n)\n",
                          "foo_test(\n    name = NAME,\n)\n\ncc_test(\n"
                          "    name = 'u',\n    tags = ['manual'],\n)\n",
                          "@@ -3,0 +4,5 @@\n+\n+cc_test(\n+    name = 'u',\n"
                          "+    tags = ['manual'],\n+)\n"),
              IsEmpty());
}

// A call that is never closed has no name past its end: it is judged.
TEST(WeakensBuild, AnUnclosedCallWithoutANameIsJudged) {
  EXPECT_THAT(SuiteChange("cc_test(\n", "cc_test(\n    tags = ['manual'],\n",
                          "@@ -1,0 +2 @@\n+    tags = ['manual'],\n"),
              SizeIs(1));
}

TEST(WeakensBuild, AChangedShardCountIsAFinding) {
  EXPECT_THAT(
      BuildChange(TargetWith("    args", "    shard_count = 4,\n    args"),
                  "@@ -8,0 +9 @@\n+    shard_count = 4,\n"),
      SizeIs(1));
}

TEST(WeakensBuild, AMacroThatCallsATestRuleIsJudgedAsOne) {
  std::string diff =
      "diff --git a/t/BUILD.bazel b/t/BUILD.bazel\n"
      "--- a/t/BUILD.bazel\n+++ b/t/BUILD.bazel\n"
      "@@ -3 +3 @@\n-    tags = ['x'],\n+    tags = ['x', 'manual'],\n";
  std::string before = "my_matrix(\n    name = 't',\n    tags = ['x'],\n)\n";
  std::string after =
      "my_matrix(\n    name = 't',\n    tags = ['x', 'manual'],\n)\n";
  ScriptedRunner runner = TwoCommits(diff, "1.1: change\n");
  runner.answers[ShowFile(true, "t/BUILD.bazel")] = Exit(0, before);
  runner.answers[ShowFile(false, "t/BUILD.bazel")] = Exit(0, after);
  runner.answers[absl::StrCat("git ls-tree -r --name-only ", kLast)] =
      Exit(0, "t/m.bzl\nt/BUILD.bazel\n");
  runner.answers[absl::StrCat("git show ", kLast, ":t/m.bzl")] =
      Exit(0,
           "load('//x:y.bzl', q_test = 'qemu_test')\n"
           "def helper(name):\n    q_test(name = name)\n"
           "def my_matrix(name, tags):\n    helper(name)\n"
           "def other(name):\n    native.cc_library(name = name)\n");
  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));
  ASSERT_EQ(report.commits.size(), 1);
  EXPECT_THAT(report.commits[0].findings, SizeIs(1));
}

TEST(WeakensBuild, TheJudgedMacrosAreTheDefsThatReachATestRule) {
  absl::flat_hash_set<std::string> macros =
      JudgedMacros({"load('//x:y.bzl', alias = 'sh_test')\n"
                    "def a(name):\n    native.cc_test(name = name)\n"
                    "def b(name):\n    a(name)\n    x = 1\n"
                    "def c(name):\n    alias(name = name)\n"
                    "def d(name):\n    native.cc_library(name = name)\n"});
  EXPECT_TRUE(macros.contains("a"));
  EXPECT_TRUE(macros.contains("b"));
  EXPECT_TRUE(macros.contains("c"));
  EXPECT_FALSE(macros.contains("d"));
}

TEST(WeakensBuild, ALoadOfSeveralLinesEndsAtItsClosingParenthesis) {
  absl::flat_hash_set<std::string> macros =
      JudgedMacros({"load(\n    '//x:y.bzl',\n    alias = 'sh_test',\n)\n"
                    "def c(name):\n    alias(name = name)\n"
                    "def d(name):\n    native.cc_library(name = name)\n"});
  EXPECT_TRUE(macros.contains("c"));
  EXPECT_FALSE(macros.contains("d"));
}

TEST(WeakensBuild, ANdebugDefineOnATestIsAFinding) {
  EXPECT_THAT(BuildChange(TargetWith("['-O2']", "['-O2', '-DNDEBUG']"),
                          "@@ -8 +8 @@\n-    copts = ['-O2'],\n"
                          "+    copts = ['-O2', '-DNDEBUG'],\n"),
              SizeIs(1));
}

// ---- A line that names the same target or value (weakens_build.h) ----------

// The CheckWeakens of the commit that changes the file `path` (t/BUILD.bazel)
// from `before` to `after`, whose `git diff -U0` is `hunks`, with `files` the
// other files the check may read at the commit, by path (any other of the
// few the tests name is absent there).
absl::StatusOr<WeakensReport> SameTargetReport(
    const std::string &before, const std::string &after,
    const std::string &hunks,
    const absl::flat_hash_map<std::string, std::string> &files,
    std::string_view path = "t/BUILD.bazel") {
  std::string diff =
      absl::StrCat("diff --git a/", path, " b/", path, "\n--- a/", path,
                   "\n+++ b/", path, "\n", hunks);
  ScriptedRunner runner = TwoCommits(diff, "1.1: change\n");
  runner.answers[ShowFile(true, path)] = Exit(0, before);
  runner.answers[ShowFile(false, path)] = Exit(0, after);
  for (const auto &[file, text] : files) {
    // A name ending in `^` is the file at the commit's parent.
    if (file.ends_with('^')) {
      runner.answers[ShowFile(true, file.substr(0, file.size() - 1))] =
          Exit(0, text);
    } else {
      runner.answers[ShowFile(false, file)] = Exit(0, text);
    }
  }
  for (std::string_view file : {"env/BUILD.bazel", "env2/BUILD.bazel",
                                "BUILD.bazel", "t/t.cc", "t.cc"}) {
    if (file != path && !files.contains(std::string(file))) {
      runner.answers[ShowFile(false, file)] = NoSuchPath(false, file);
    }
    if (file != path && !files.contains(absl::StrCat(file, "^"))) {
      runner.answers[ShowFile(true, file)] = NoSuchPath(true, file);
    }
  }
  return CheckWeakens(runner, MakeOptions());
}

// The findings of SameTargetReport.
std::vector<WeakensFinding> SameTargetChange(
    const std::string &before, const std::string &after,
    const std::string &hunks,
    const absl::flat_hash_map<std::string, std::string> &files,
    std::string_view path = "t/BUILD.bazel") {
  absl::StatusOr<WeakensReport> report =
      SameTargetReport(before, after, hunks, files, path);
  EXPECT_TRUE(report.ok()) << report.status();
  if (!report.ok() || report->commits.empty()) return {};
  return report->commits[0].findings;
}

constexpr char kDataOld[] =
    "cc_test(\n    name = 't',\n    data = ['@alpine_x//:x'],\n)\n";
constexpr char kDataHunk[] =
    "@@ -3 +3 @@\n-    data = ['@alpine_x//:x'],\n+    data = ['%s'],\n";

std::string DataNow(std::string_view label) {
  return absl::StrCat("cc_test(\n    name = 't',\n    data = ['", label,
                      "'],\n)\n");
}

std::string DataHunk(std::string_view label) {
  return absl::StrReplaceAll(kDataHunk, {{"%s", label}});
}

constexpr char kAliasToOld[] =
    "alias(\n    name = \"x\",\n    actual = \"@alpine_x//:x\",\n)\n";

TEST(WeakensSameTarget, AnAliasOfTheOldLabelIsNoFinding) {
  EXPECT_THAT(
      SameTargetChange(kDataOld, DataNow("//env:x"), DataHunk("//env:x"),
                       {{"env/BUILD.bazel", kAliasToOld}}),
      IsEmpty());
}

TEST(WeakensSameTarget, AnAliasOfAnotherLabelIsAFinding) {
  EXPECT_THAT(
      SameTargetChange(kDataOld, DataNow("//env:x"), DataHunk("//env:x"),
                       {{"env/BUILD.bazel",
                         "alias(\n    name = \"x\",\n"
                         "    actual = \"@alpine_y//:y\",\n)\n"}}),
      SizeIs(1));
}

TEST(WeakensSameTarget, ALabelWithNoAliasIsAFinding) {
  EXPECT_THAT(
      SameTargetChange(kDataOld, DataNow("//env:x"), DataHunk("//env:x"), {}),
      SizeIs(1));
  EXPECT_THAT(
      SameTargetChange(kDataOld, DataNow("//env:x"), DataHunk("//env:x"),
                       {{"env/BUILD.bazel",
                         "alias(\n    name = \"z\",\n"
                         "    actual = \"@alpine_x//:x\",\n)\n"}}),
      SizeIs(1));
}

TEST(WeakensSameTarget, AnAliasTheCheckCannotReadIsAFinding) {
  for (std::string_view build :
       {"alias(\n    name = \"x\",\n    actual = select({\n"
        "        \"//a\": \"@alpine_x//:x\",\n    }),\n)\n",
        "alias(\n    name = \"x\",\n    actual = _X,\n)\n",
        "alias(\n    name = \"x\",\n"
        "    actual = \"@alpine_\" + \"x//:x\",\n)\n",
        "_alias(\n    name = \"x\",\n    actual = \"@alpine_x//:x\",\n)\n",
        "def f():\n    alias(\n        name = \"x\",\n"
        "        actual = \"@alpine_x//:x\",\n    )\n",
        "alias(\n    actual = \"@alpine_x//:x\",\n)\n",
        "alias(\n    name = \"x\",\n    actual = \"x\",\n)\n",
        "alias(\n    name = \"x\",\n    actual = \"@alpine_x//:x\",\n"}) {
    EXPECT_THAT(
        SameTargetChange(kDataOld, DataNow("//env:x"), DataHunk("//env:x"),
                         {{"env/BUILD.bazel", std::string(build)}}),
        SizeIs(1))
        << build;
  }
}

TEST(WeakensSameTarget, AChainOfAliasesToTheOldLabelIsNoFinding) {
  EXPECT_THAT(SameTargetChange(
                  kDataOld, DataNow("//env:x"), DataHunk("//env:x"),
                  {{"env/BUILD.bazel",
                    "alias(\n    name = \"x\",\n    actual = \"//env2\",\n)\n"},
                   {"env2/BUILD.bazel",
                    "alias(\n    name = \"env2\",\n"
                    "    actual = \"@alpine_x//:x\",\n)\n"}}),
              IsEmpty());
}

TEST(WeakensSameTarget, ALabelInAnotherSpellingIsNoFinding) {
  std::string before =
      "cc_test(\n    name = 't',\n    data = ['//t:d', '@@r//p'],\n)\n";
  std::string after =
      "cc_test(\n    name = 't',\n    data = [':d', '@r//p:p'],\n)\n";
  EXPECT_THAT(SameTargetChange(before, after,
                               "@@ -3 +3 @@\n-    data = ['//t:d', '@@r//p'],\n"
                               "+    data = [':d', '@r//p:p'],\n",
                               {}),
              IsEmpty());
}

TEST(WeakensSameTarget, ADroppedDataItemBesideAnAliasIsStillAFinding) {
  std::string before =
      "cc_test(\n    name = 't',\n    data = [\n        '@alpine_x//:x',\n"
      "        '@alpine_y//:y',\n    ],\n)\n";
  std::string after =
      "cc_test(\n    name = 't',\n    data = [\n        '//env:x',\n"
      "    ],\n)\n";
  EXPECT_THAT(SameTargetChange(before, after,
                               "@@ -4,2 +4 @@\n-        '@alpine_x//:x',\n"
                               "-        '@alpine_y//:y',\n"
                               "+        '//env:x',\n",
                               {{"env/BUILD.bazel", kAliasToOld}}),
              SizeIs(1));
}

constexpr char kEnvOld[] =
    "cc_test(\n    name = 't',\n    srcs = ['t.cc'],\n"
    "    env = {'OLD_KEY': '$(rootpath :d)'},\n)\n";

std::string EnvNow(std::string_view key, std::string_view value) {
  return absl::StrCat(
      "cc_test(\n    name = 't',\n    srcs = ['t.cc'],\n    env = {'", key,
      "': '", value, "'},\n)\n");
}

std::string EnvHunk(std::string_view key, std::string_view value) {
  return absl::StrCat(
      "@@ -4 +4 @@\n-    env = {'OLD_KEY': '$(rootpath :d)'},\n",
      "+    env = {'", key, "': '", value, "'},\n");
}

TEST(WeakensSameTarget, AnEnvKeyRenamedWithItsSourceIsNoFinding) {
  EXPECT_THAT(SameTargetChange(
                  kEnvOld, EnvNow("KEY", "$(rootpath :d)"),
                  EnvHunk("KEY", "$(rootpath :d)"),
                  {{"t/t.cc", "x = Env(\"KEY\");  // KEY_HOST is more\n"}}),
              IsEmpty());
}

// The same rename in a target a comprehension makes, in both shapes: the
// sources of the call are read through the `[`.
TEST(WeakensSameTarget, AnEnvKeyRenamedInAComprehensionTargetIsNoFinding) {
  std::string alone =
      "[\n    cc_test(\n        name = 't_' + f,\n        srcs = ['t.cc'],\n"
      "        env = {'OLD_KEY': '$(rootpath :d)'},\n    )\n"
      "    for f in ['x']\n]\n";
  std::string joined =
      "[cc_test(\n    name = 't_' + f,\n    srcs = ['t.cc'],\n"
      "    env = {'OLD_KEY': '$(rootpath :d)'},\n) for f in ['x']]\n";
  EXPECT_THAT(SameTargetChange(
                  alone, absl::StrReplaceAll(alone, {{"OLD_KEY", "KEY"}}),
                  "@@ -5 +5 @@\n-        env = {'OLD_KEY': '$(rootpath :d)'},\n"
                  "+        env = {'KEY': '$(rootpath :d)'},\n",
                  {{"t/t.cc", "x = Env(\"KEY\");\n"}}),
              IsEmpty());
  EXPECT_THAT(SameTargetChange(
                  joined, absl::StrReplaceAll(joined, {{"OLD_KEY", "KEY"}}),
                  "@@ -4 +4 @@\n-    env = {'OLD_KEY': '$(rootpath :d)'},\n"
                  "+    env = {'KEY': '$(rootpath :d)'},\n",
                  {{"t/t.cc", "x = Env(\"KEY\");\n"}}),
              IsEmpty());
}

TEST(WeakensSameTarget, AnEnvKeyRenamedButStillReadUnderTheOldNameIsAFinding) {
  EXPECT_THAT(
      SameTargetChange(kEnvOld, EnvNow("KEY", "$(rootpath :d)"),
                       EnvHunk("KEY", "$(rootpath :d)"),
                       {{"t/t.cc", "Env(\"KEY\"); Env(\"OLD_KEY\");\n"}}),
      SizeIs(1));
}

TEST(WeakensSameTarget, AnEnvKeyRenamedButNeverReadUnderTheNewNameIsAFinding) {
  EXPECT_THAT(SameTargetChange(kEnvOld, EnvNow("KEY", "$(rootpath :d)"),
                               EnvHunk("KEY", "$(rootpath :d)"),
                               {{"t/t.cc", "Env(\"KEY_HOST\");\n"}}),
              SizeIs(1));
}

TEST(WeakensSameTarget, AnEnvKeyRenamedWithAnotherValueIsAFinding) {
  EXPECT_THAT(SameTargetChange(kEnvOld, EnvNow("KEY", "$(rootpath :e)"),
                               EnvHunk("KEY", "$(rootpath :e)"),
                               {{"t/t.cc", "x = Env(\"KEY\");\n"}}),
              SizeIs(1));
}

TEST(WeakensSameTarget, AnEnvValueChangedUnderTheSameKeyIsAFinding) {
  EXPECT_THAT(
      SameTargetChange(kEnvOld, EnvNow("OLD_KEY", "1"), EnvHunk("OLD_KEY", "1"),
                       {{"t/t.cc", "x = Env(\"OLD_KEY\");\n"}}),
      SizeIs(1));
}

TEST(WeakensSameTarget, AOneLineAliasIsRead) {
  EXPECT_THAT(
      SameTargetChange(kDataOld, DataNow("//env:x"), DataHunk("//env:x"),
                       {{"env/BUILD.bazel",
                         "alias(name = \"x\", actual = \"@alpine_x//:x\")\n"}}),
      IsEmpty());
}

TEST(WeakensSameTarget, AnAliasOfItselfIsAFinding) {
  EXPECT_THAT(
      SameTargetChange(kDataOld, DataNow("//env:x"), DataHunk("//env:x"),
                       {{"env/BUILD.bazel",
                         "alias(\n    name = \"x\",\n"
                         "    actual = \"//env:x\",\n)\n"}}),
      SizeIs(1));
}

TEST(WeakensSameTarget, TwoDataLinesThroughOneAliasFileAreNoFinding) {
  std::string before =
      "cc_test(\n    name = 't',\n    data = [\n        '@alpine_x//:x',\n"
      "        '@alpine_y//:y',\n    ],\n)\n";
  std::string after =
      "cc_test(\n    name = 't',\n    data = [\n        '//env:x',\n"
      "        '//env:y',\n    ],\n)\n";
  EXPECT_THAT(
      SameTargetChange(
          before, after,
          "@@ -4,2 +4,2 @@\n-        '@alpine_x//:x',\n"
          "-        '@alpine_y//:y',\n+        '//env:x',\n+        "
          "'//env:y',\n",
          {{"env/BUILD.bazel",
            "alias(\n    name = \"x\",\n    actual = \"@alpine_x//:x\",\n)\n"
            "alias(\n    name = \"y\",\n    actual = "
            "\"@alpine_y//:y\",\n)\n"}}),
      IsEmpty());
}

TEST(WeakensSameTarget, AnAliasInTheRootPackageIsRead) {
  std::string after = absl::StrCat(DataNow("//:x"),
                                   "alias(\n    name = \"x\",\n"
                                   "    actual = \"@alpine_x//:x\",\n)\n");
  EXPECT_THAT(
      SameTargetChange(kDataOld, after, DataHunk("//:x"), {}, "BUILD.bazel"),
      IsEmpty());
}

TEST(WeakensSameTarget, ALabelInAnotherFileOfTheTreeIsReadAtTheCommit) {
  std::string_view hunks =
      "@@ -2 +2 @@\n-        \"@alpine_x//:x\",\n"
      "-        \"K\": \"@alpine_x//:x\",\n+        \"//env:x\",\n"
      "+        \"K\": \"//env:x\",\n";
  EXPECT_THAT(
      SameTargetChange("", "", std::string(hunks),
                       {{"env/BUILD.bazel", kAliasToOld}}, "test/q.bzl"),
      IsEmpty());
}

TEST(WeakensSameTarget, AnAliasFileGitCannotShowIsAnError) {
  std::string diff =
      "diff --git a/t/BUILD.bazel b/t/BUILD.bazel\n"
      "--- a/t/BUILD.bazel\n+++ b/t/BUILD.bazel\n" +
      DataHunk("//env:x");
  ScriptedRunner runner = TwoCommits(diff, "1.1: change\n");
  runner.answers[ShowFile(true, "t/BUILD.bazel")] = Exit(0, kDataOld);
  runner.answers[ShowFile(false, "t/BUILD.bazel")] =
      Exit(0, DataNow("//env:x"));
  runner.answers[ShowFile(false, "env/BUILD.bazel")] = Exit(1, "boom\n");
  EXPECT_THAT(CheckWeakens(runner, MakeOptions()),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("boom")));
}

TEST(WeakensSameTarget, TextThatIsNoLabelIsComparedAsBefore) {
  std::string before =
      "cc_test(\n    name = 't',\n    data = ['x@y a//b http://z @ q a:b "
      "//'],\n)\n";
  std::string after =
      "cc_test(\n    name = 't',\n"
      "    data = ['x@y a//b http://z @ q a:b // c'],\n)\n";
  EXPECT_THAT(SameTargetChange(
                  before, after,
                  "@@ -3 +3 @@\n-    data = ['x@y a//b http://z @ q a:b //'],\n"
                  "+    data = ['x@y a//b http://z @ q a:b // c'],\n",
                  {}),
              SizeIs(1));
}

TEST(WeakensSameTarget,
     AnEnvKeyOfAMultiLineDictRenamedWithItsSourceIsNoFinding) {
  std::string before =
      "cc_test(\n    name = 't',\n    srcs = [\n        't.cc',\n    ],\n"
      "    env = {\n        'OLD_KEY': '$(rootpath :d)',\n    },\n)\n";
  std::string after = absl::StrReplaceAll(before, {{"OLD_KEY", "KEY"}});
  EXPECT_THAT(
      SameTargetChange(before, after,
                       "@@ -7 +7 @@\n-        'OLD_KEY': '$(rootpath :d)',\n"
                       "+        'KEY': '$(rootpath :d)',\n",
                       {{"t/t.cc", "XKEY KEY_HOST Env(\"KEY\") KEY"}}),
      IsEmpty());
}

TEST(WeakensSameTarget,
     AnEnvKeyRenamedInASourceThatStartsWithTheOldOneIsAFinding) {
  EXPECT_THAT(SameTargetChange(kEnvOld, EnvNow("KEY", "$(rootpath :d)"),
                               EnvHunk("KEY", "$(rootpath :d)"),
                               {{"t/t.cc", "OLD_KEY"}}),
              SizeIs(1));
}

TEST(WeakensSameTarget, SourcesThatAreLabelsAreNotReadAndAPlainOneIs) {
  std::string before =
      "cc_test(\n    name = 't',\n"
      "    srcs = [':gen', '//p:q', '@r//:s', 't.cc'],\n"
      "    env = {'OLD_KEY': '$(rootpath :d)'},\n)\n";
  std::string after = absl::StrReplaceAll(before, {{"OLD_KEY", "KEY"}});
  EXPECT_THAT(SameTargetChange(
                  before, after,
                  "@@ -4 +4 @@\n-    env = {'OLD_KEY': '$(rootpath :d)'},\n"
                  "+    env = {'KEY': '$(rootpath :d)'},\n",
                  {{"t/t.cc", "Env(\"KEY\")"}}),
              IsEmpty());
}

TEST(WeakensSameTarget, SourcesThatAreNotPlainStringsAreNotRead) {
  std::string before =
      "cc_test(\n    name = 't',\n    srcs = ['t.cc'] + glob(['*.h']),\n"
      "    env = {'OLD_KEY': '$(rootpath :d)'},\n)\n";
  std::string after = absl::StrReplaceAll(before, {{"OLD_KEY", "KEY"}});
  EXPECT_THAT(SameTargetChange(
                  before, after,
                  "@@ -4 +4 @@\n-    env = {'OLD_KEY': '$(rootpath :d)'},\n"
                  "+    env = {'KEY': '$(rootpath :d)'},\n",
                  {{"t/t.cc", "Env(\"KEY\")"}}),
              SizeIs(1));
}

TEST(WeakensSameTarget, ACallThatNeverClosesIsReadToTheEndOfTheFile) {
  std::string before =
      "cc_test(\n    name = 't',\n    srcs = ['t.cc'],\n"
      "    env = {'OLD_KEY': '$(rootpath :d)'},\n";
  std::string after = absl::StrReplaceAll(before, {{"OLD_KEY", "KEY"}});
  EXPECT_THAT(SameTargetChange(
                  before, after,
                  "@@ -4 +4 @@\n-    env = {'OLD_KEY': '$(rootpath :d)'},\n"
                  "+    env = {'KEY': '$(rootpath :d)'},\n",
                  {{"t/t.cc", "Env(\"KEY\")"}}),
              IsEmpty());
}

TEST(WeakensSameTarget, AnEnvKeyInTheRootPackageIsReadFromItsSources) {
  std::string before =
      "cc_test(\n    name = 't',\n    srcs = ['t.cc'],\n"
      "    env = {'OLD_KEY': '$(rootpath :d)'},\n)\n";
  std::string after = absl::StrReplaceAll(before, {{"OLD_KEY", "KEY"}});
  EXPECT_THAT(SameTargetChange(
                  before, after,
                  "@@ -4 +4 @@\n-    env = {'OLD_KEY': '$(rootpath :d)'},\n"
                  "+    env = {'KEY': '$(rootpath :d)'},\n",
                  {{"t.cc", "Env(\"KEY\")"}}, "BUILD.bazel"),
              IsEmpty());
}

// ---- An added env path the test newly reads --------------------------------

constexpr char kEnvBefore[] =
    "cc_test(\n    name = 't',\n    srcs = ['t.cc'],\n)\n";

std::string EnvAdded(std::string_view srcs, std::string_view value) {
  return absl::StrCat("cc_test(\n    name = 't',\n    srcs = ", srcs,
                      ",\n    env = {'KEY': '", value, "'},\n)\n");
}

std::string EnvAddedHunk(std::string_view value) {
  return absl::StrCat("@@ -3,0 +4 @@\n+    env = {'KEY': '", value, "'},\n");
}

std::vector<WeakensFinding> EnvAddedChange(std::string_view srcs,
                                           std::string_view value,
                                           std::string_view parent_source,
                                           std::string_view source) {
  return SameTargetChange(kEnvBefore, EnvAdded(srcs, value),
                          EnvAddedHunk(value),
                          {{"t/t.cc", std::string(source)},
                           {"t/t.cc^", std::string(parent_source)}});
}

TEST(WeakensSameTarget, AnAddedEnvPathTheSourceNewlyReadsIsNoFinding) {
  for (std::string_view function : {"rootpath", "rootpaths", "location",
                                    "locations", "execpath", "execpaths"}) {
    EXPECT_THAT(EnvAddedChange("['t.cc']", absl::StrCat("$(", function, " :d)"),
                               "", "Env(\"KEY\")"),
                IsEmpty())
        << function;
  }
}

TEST(WeakensSameTarget, AnAddedEnvLiteralTheSourceNewlyReadsIsAFinding) {
  EXPECT_THAT(EnvAddedChange("['t.cc']", "1", "", "Env(\"KEY\")"), SizeIs(1));
}

TEST(WeakensSameTarget, AnAddedEnvPathTheSourceAlreadyReadIsAFinding) {
  EXPECT_THAT(EnvAddedChange("['t.cc']", "$(rootpath :d)", "Env(\"KEY\")",
                             "Env(\"KEY\")"),
              SizeIs(1));
}

TEST(WeakensSameTarget, AnAddedEnvPathWithNoSourceChangeIsAFinding) {
  EXPECT_THAT(EnvAddedChange("['t.cc']", "$(rootpath :d)", "", "Env(\"X\")"),
              SizeIs(1));
}

TEST(WeakensSameTarget, AnAddedMixedEnvStringIsAFinding) {
  EXPECT_THAT(
      EnvAddedChange("['t.cc']", "$(rootpath :d) --flag", "", "Env(\"KEY\")"),
      SizeIs(1));
}

TEST(WeakensSameTarget, AnAddedEnvPathOfSourcesThatAreNotPlainIsAFinding) {
  EXPECT_THAT(EnvAddedChange("['t.cc'] + glob(['*.h'])", "$(rootpath :d)", "",
                             "Env(\"KEY\")"),
              SizeIs(1));
}

// An env entry line `entry` added to a test whose source t.cc newly reads
// KEY (and KEY only), in the attribute `attribute`.
std::vector<WeakensFinding> EnvEntryAdded(
    std::string_view attribute, std::string_view entry,
    std::string_view srcs = "['t.cc']",
    std::string_view source = "Env(\"KEY\")",
    std::string_view path = "t/BUILD.bazel") {
  std::string after =
      absl::StrCat("cc_test(\n    name = 't',\n    srcs = ", srcs, ",\n    ",
                   attribute, " = {", entry, "},\n)\n");
  std::string dir = path == "BUILD.bazel" ? "" : "t/";
  return SameTargetChange(
      kEnvBefore, after,
      absl::StrCat("@@ -3,0 +4 @@\n+    ", attribute, " = {", entry, "},\n"),
      {{absl::StrCat(dir, "t.cc"), std::string(source)},
       {absl::StrCat(dir, "t.cc^"), ""},
       {absl::StrCat(dir, "t2.cc"), ""},
       {absl::StrCat(dir, "t2.cc^"), ""}},
      path);
}

TEST(WeakensSameTarget, AnAddedEnvEntryOfAnotherShapeIsAFinding) {
  for (std::string_view value :
       {"'$(rootpath)'", "'$(foo :d)'", "'$(rootpath )'", "'$(rootpath :d'",
        "'$(rootpath :d))'", "'$(rootpath $(x))'", "'x$(rootpath :d)'", "VALUE",
        "'$(rootpath :d)' + 'x'", "'$(rootpath :d)", "KEY_ONLY"}) {
    EXPECT_THAT(EnvEntryAdded("env", absl::StrCat("'KEY': ", value)), SizeIs(1))
        << value;
  }
  EXPECT_THAT(EnvEntryAdded("env", "'KEY' '$(rootpath :d)'"), SizeIs(1));
  EXPECT_THAT(EnvEntryAdded("env", "'KEY':"), SizeIs(1));
}

TEST(WeakensSameTarget, AnAddedPathEntryOfAnotherAttributeIsAFinding) {
  EXPECT_THAT(EnvEntryAdded("args", "'KEY': '$(rootpath :d)'"), SizeIs(1));
}

TEST(WeakensSameTarget, AnAddedEnvPathIsReadThroughLabelsAndSeveralSources) {
  EXPECT_THAT(EnvEntryAdded("env", "'KEY': \"$(rootpath :d)\"",
                            "[':gen', '//p:q', '@r//:s', 't.cc']"),
              IsEmpty());
  EXPECT_THAT(
      EnvEntryAdded("env", "'KEY': '$(rootpath :d)'", "['t.cc', 't2.cc']"),
      IsEmpty());
}

TEST(WeakensSameTarget, AnAddedEnvPathInTheRootPackageIsRead) {
  EXPECT_THAT(EnvEntryAdded("env", "'KEY': '$(rootpath :d)'", "['t.cc']",
                            "Env(\"KEY\")", "BUILD.bazel"),
              IsEmpty());
}

TEST(WeakensSameTarget, LinesThatAreNoEnvEntryKeepTheirFindings) {
  std::string before =
      "cc_test(\n    name = 't',\n    env = {\n        'A': 'x',\n"
      "        'a',\n        'B': 'x',\n        'D': 'x',\n"
      "        'abc\n    },\n)\n";
  std::string after =
      "cc_test(\n    name = 't',\n    env = {\n        'A B': 'x',\n"
      "        'z',\n        '': 'x',\n        {'E': 'x',\n"
      "        'abd\n    },\n)\n";
  std::vector<WeakensFinding> findings =
      SameTargetChange(before, after,
                       "@@ -4 +4 @@\n-        'A': 'x',\n+        'A B': 'x',\n"
                       "@@ -5 +5 @@\n-        'a',\n+        'z',\n"
                       "@@ -6 +6 @@\n-        'B': 'x',\n+        '': 'x',\n"
                       "@@ -7 +7 @@\n-        'D': 'x',\n+        {'E': 'x',\n"
                       "@@ -8 +8 @@\n-        'abc\n+        'abd\n",
                       {});
  EXPECT_THAT(findings, Not(IsEmpty()));
}

// ---- Test inputs a cmdline may change (tools/weakens_input_keys.txt) --------

// The line of the second literal of the cmdline, and the width of its
// indent, as CmdlineTarget lays them out.
constexpr int kPlainCmdlineLine = 4;
constexpr int kComprehensionCmdlineLine = 5;
constexpr size_t kPlainPad = 15;
constexpr size_t kComprehensionPad = 19;

// A test target whose `cmdline` is two literals joined, the second on a line
// of its own, as test/qemu/BUILD.bazel writes the long ones: a plain target
// (its cmdline on lines 3 and 4) or the target of a comprehension (lines 4
// and 5).
std::string CmdlineTarget(bool comprehension, std::string_view first,
                          std::string_view second) {
  std::string indent = comprehension ? "        " : "    ";
  std::string call =
      absl::StrCat(indent, "name = \"t\",\n", indent, "cmdline = (\"", first,
                   "\" +\n", indent, "           \"", second, "\"),\n", indent,
                   "size = \"medium\",\n");
  if (comprehension) {
    return absl::StrCat("[\n    qemu_test(\n", call,
                        "    )\n    for fs in [\"a\"]\n]\n");
  }
  return absl::StrCat("qemu_test(\n", call, ")\n");
}

// The `git diff -U0` of the change of that cmdline.
std::string CmdlineHunk(bool comprehension, std::string_view from_first,
                        std::string_view from_second, std::string_view to_first,
                        std::string_view to_second) {
  std::string indent = comprehension ? "        " : "    ";
  int line =
      (comprehension ? kComprehensionCmdlineLine : kPlainCmdlineLine) - 1;
  auto side = [&](std::string_view sign, std::string_view first,
                  std::string_view second) {
    return absl::StrCat(sign, indent, "cmdline = (\"", first, "\" +\n", sign,
                        indent, "           \"", second, "\"),\n");
  };
  return absl::StrCat("@@ -", line, ",2 +", line, ",2 @@\n",
                      side("-", from_first, from_second),
                      side("+", to_first, to_second));
}

// Where the findings of a printed report end: at what is not waived, or the
// fix.
size_t FindingsEnd(const std::string &text) {
  return std::min(text.find("not waived, commit "), text.find("fix: "));
}

// The findings of a report, as it prints them (none: empty).
std::string FindingsOf(const absl::StatusOr<WeakensReport> &report) {
  if (!report.ok()) return absl::StrCat("no report: ", report.status());
  if (report->commits.empty()) return "";
  std::string text = FormatWeakensReport(*report);
  size_t first = text.find("  changed expected value");
  return text.substr(first, FindingsEnd(text) - first);
}

// The findings of the change of a cmdline, as the report prints them.
std::string CmdlineFindingText(bool comprehension, std::string_view from_first,
                               std::string_view from_second,
                               std::string_view to_first,
                               std::string_view to_second) {
  return FindingsOf(SameTargetReport(
      CmdlineTarget(comprehension, from_first, from_second),
      CmdlineTarget(comprehension, to_first, to_second),
      CmdlineHunk(comprehension, from_first, from_second, to_first, to_second),
      {}));
}

TEST(WeakensInputs, TheRefusedCaseOfTheTimeTravelStressTestIsNoFinding) {
  EXPECT_EQ(CmdlineFindingText(false,
                               "stress_seed=1 stress_fsx_seed=1 "
                               "stress_ops=60 ",
                               "stress_fsx_ops=600",
                               "stress_seed=1 stress_fsx_seed=1 "
                               "stress_ops=250 ",
                               "stress_fsx_ops=2500"),
            "");
}

TEST(WeakensInputs, AGrownValueIsNoFindingInAPlainOrAComprehensionTarget) {
  for (bool comprehension : {false, true}) {
    EXPECT_EQ(CmdlineFindingText(comprehension, "stress_seed=1 stress_ops=60 ",
                                 "stress_fsx_ops=600",
                                 "stress_seed=1 stress_ops=250 ",
                                 "stress_fsx_ops=2500"),
              "")
        << comprehension;
  }
}

// What the report prints of a finding on the quoted second line of the
// cmdline of CmdlineTarget, changed from `from` to `to`.
std::string Printed(bool comprehension, std::string_view from,
                    std::string_view to) {
  std::string pad(comprehension ? kComprehensionPad : kPlainPad, ' ');
  return absl::StrCat(
      "  changed expected value at t/BUILD.bazel:",
      comprehension ? kComprehensionCmdlineLine : kPlainCmdlineLine, "\n    - ",
      pad, "\"", from, "\"),\n    + ", pad, "\"", to, "\"),\n");
}

TEST(WeakensInputs, AShrunkValueIsAFinding) {
  EXPECT_EQ(CmdlineFindingText(false, "stress_ops=250 ", "stress_fsx_ops=2500",
                               "stress_ops=60 ", "stress_fsx_ops=600"),
            Printed(false, "stress_fsx_ops=2500", "stress_fsx_ops=600"));
}

TEST(WeakensInputs, AGrownValueThatIsNoIntegerIsAFinding) {
  EXPECT_EQ(CmdlineFindingText(true, "stress_ops=60 ", "stress_fsx_ops=2500",
                               "stress_ops=60 ", "stress_fsx_ops=many"),
            Printed(true, "stress_fsx_ops=2500", "stress_fsx_ops=many"));
  EXPECT_EQ(CmdlineFindingText(false, "stress_ops=60 ", "stress_fsx_ops=x",
                               "stress_ops=60 ", "stress_fsx_ops=2500"),
            Printed(false, "stress_fsx_ops=x", "stress_fsx_ops=2500"));
}

TEST(WeakensInputs, AKeyNotInTheTableChangedIsAFinding) {
  EXPECT_EQ(CmdlineFindingText(false, "stress_ops=60 ", "stress_seed=1",
                               "stress_ops=60 ", "stress_seed=2"),
            Printed(false, "stress_seed=1", "stress_seed=2"));
}

TEST(WeakensInputs, AWordDroppedOrAddedIsAFinding) {
  // A word dropped: the quoted line changes, and the check says so as ever.
  EXPECT_EQ(
      CmdlineFindingText(false, "stress_ops=60 ",
                         "stress_fsx_ops=600 stress_seed=1", "stress_ops=60 ",
                         "stress_fsx_ops=600"),
      Printed(false, "stress_fsx_ops=600 stress_seed=1", "stress_fsx_ops=600"));
  // A word added to the value of a grown key: today's rule, a finding.
  EXPECT_EQ(
      CmdlineFindingText(false, "stress_ops=60 ", "stress_fsx_ops=600",
                         "stress_ops=250 ", "stress_fsx_ops=2500 stress_new=1"),
      Printed(false, "stress_fsx_ops=600", "stress_fsx_ops=2500 stress_new=1"));
}

TEST(WeakensInputs, AKeyRenamedOrADuplicatedKeyIsAFinding) {
  EXPECT_THAT(CmdlineFindingText(false, "stress_ops=60 ", "stress_fsx_ops=600",
                                 "stress_ops=60 ", "stress_fsx_opz=2500"),
              Not(IsEmpty()));
  EXPECT_THAT(CmdlineFindingText(false, "stress_ops=60 ", "stress_fsx_ops=600",
                                 "stress_ops=60 ",
                                 "stress_fsx_ops=2500 stress_fsx_ops=3000"),
              Not(IsEmpty()));
}

TEST(WeakensInputs, OneFreeKeyAndOneThatShrankStillMakeTheFinding) {
  EXPECT_EQ(CmdlineFindingText(true, "stress_ops=60 ", "stress_fsx_ops=2500",
                               "stress_ops=250 ", "stress_fsx_ops=600"),
            Printed(true, "stress_fsx_ops=2500", "stress_fsx_ops=600"));
}

TEST(WeakensInputs, AListThatGainsAnElementIsNoFindingAndOneThatLosesIsOne) {
  for (bool comprehension : {false, true}) {
    EXPECT_EQ(
        CmdlineFindingText(comprehension, "dcfs_ace_count=20 ",
                           "dcfs_ace_sequences=a:b,c:d", "dcfs_ace_count=20 ",
                           "dcfs_ace_sequences=c:d,e:f,a:b"),
        "")
        << comprehension;
  }
  EXPECT_EQ(CmdlineFindingText(
                false, "dcfs_ace_count=20 ", "dcfs_ace_sequences=a:b,c:d",
                "dcfs_ace_count=20 ", "dcfs_ace_sequences=a:b,e:f"),
            Printed(false, "dcfs_ace_sequences=a:b,c:d",
                    "dcfs_ace_sequences=a:b,e:f"));
  EXPECT_EQ(
      CmdlineFindingText(false, "dcfs_ace_count=20 ", "dcfs_ace_kinds=one,pair",
                         "dcfs_ace_count=20 ", "dcfs_ace_kinds=one,pair,split"),
      "");
  EXPECT_THAT(CmdlineFindingText(false, "dcfs_ace_count=20 ",
                                 "dcfs_ace_kinds=one,pair,split",
                                 "dcfs_ace_count=20 ", "dcfs_ace_kinds=one"),
              Not(IsEmpty()));
}

TEST(WeakensInputs, AWordWithNoValueKeptIsNoFinding) {
  EXPECT_EQ(
      CmdlineFindingText(false, "verbose stress_ops=60 ", "stress_fsx_ops=600",
                         "verbose stress_ops=250 ", "stress_fsx_ops=2500"),
      "");
}

TEST(WeakensInputs, AValueThatIsNoPlainIntegerIsAFinding) {
  EXPECT_EQ(CmdlineFindingText(false, "stress_ops=60 ", "stress_fsx_ops=-5",
                               "stress_ops=60 ", "stress_fsx_ops=2500"),
            Printed(false, "stress_fsx_ops=-5", "stress_fsx_ops=2500"));
  EXPECT_EQ(CmdlineFindingText(false, "stress_ops=60 ", "stress_fsx_ops=+600",
                               "stress_ops=60 ", "stress_fsx_ops=2500"),
            Printed(false, "stress_fsx_ops=+600", "stress_fsx_ops=2500"));
  EXPECT_EQ(CmdlineFindingText(false, "stress_ops=60 ", "stress_fsx_ops=600",
                               "stress_ops=60 ", "stress_fsx_ops=+2500"),
            Printed(false, "stress_fsx_ops=600", "stress_fsx_ops=+2500"));
}

TEST(WeakensInputs, AKeyTwiceBeforeIsAFinding) {
  EXPECT_EQ(CmdlineFindingText(false, "stress_ops=60 ",
                               "stress_fsx_ops=600 stress_fsx_ops=700",
                               "stress_ops=60 ", "stress_fsx_ops=2500"),
            Printed(false, "stress_fsx_ops=600 stress_fsx_ops=700",
                    "stress_fsx_ops=2500"));
}

// A cmdline of two literals joined by a `+` that ends its line, with no
// bracket round them, is read whole, but its second line is in no attribute
// the check can place: that line keeps its finding.
TEST(WeakensInputs, ALiteralContinuedAfterAPlusWithNoBracketKeepsItsFinding) {
  std::string before =
      "qemu_test(\n    name = \"t\",\n    cmdline = \"stress_ops=60 \" +\n"
      "              \"stress_fsx_ops=600\",\n)\n";
  std::string after =
      "qemu_test(\n    name = \"t\",\n    cmdline = \"stress_ops=250 \" +\n"
      "              \"stress_fsx_ops=2500\",\n)\n";
  EXPECT_EQ(FindingsOf(SameTargetReport(
                before, after,
                "@@ -3,2 +3,2 @@\n-    cmdline = \"stress_ops=60 \" +\n"
                "-              \"stress_fsx_ops=600\",\n"
                "+    cmdline = \"stress_ops=250 \" +\n"
                "+              \"stress_fsx_ops=2500\",\n",
                {})),
            "  changed expected value at t/BUILD.bazel:4\n"
            "    -               \"stress_fsx_ops=600\",\n"
            "    +               \"stress_fsx_ops=2500\",\n");
}

TEST(WeakensInputs, ACmdlineThatNeverClosesKeepsItsFinding) {
  std::string before =
      "qemu_test(\n    name = \"t\",\n    cmdline = (\"stress_ops=60 \" +\n"
      "               \"stress_fsx_ops=600\"\n";
  std::string after =
      "qemu_test(\n    name = \"t\",\n    cmdline = (\"stress_ops=250 \" +\n"
      "               \"stress_fsx_ops=2500\"\n";
  EXPECT_EQ(FindingsOf(SameTargetReport(
                before, after,
                "@@ -3,2 +3,2 @@\n-    cmdline = (\"stress_ops=60 \" +\n"
                "-               \"stress_fsx_ops=600\"\n"
                "+    cmdline = (\"stress_ops=250 \" +\n"
                "+               \"stress_fsx_ops=2500\"\n",
                {})),
            "  changed expected value at t/BUILD.bazel:4\n"
            "    -                \"stress_fsx_ops=600\"\n"
            "    +                \"stress_fsx_ops=2500\"\n");
}

// A grown cmdline frees only its own lines: another change of the same hunk
// keeps its finding.
TEST(WeakensInputs, ATagAddedBesideAGrownCmdlineKeepsItsFinding) {
  std::string before =
      CmdlineTarget(false, "stress_ops=60 ", "stress_fsx_ops=600");
  std::string after = absl::StrReplaceAll(
      CmdlineTarget(false, "stress_ops=250 ", "stress_fsx_ops=2500"),
      {{"    size", "    tags = [\"manual\"],\n    size"}});
  EXPECT_EQ(FindingsOf(SameTargetReport(
                before, after,
                absl::StrCat(
                    CmdlineHunk(false, "stress_ops=60 ", "stress_fsx_ops=600",
                                "stress_ops=250 ", "stress_fsx_ops=2500"),
                    "@@ -4,0 +5 @@\n+    tags = [\"manual\"],\n"),
                {})),
            "  changed expected value at t/BUILD.bazel:5\n"
            "    - \n"
            "    +     tags = [\"manual\"],\n");
}

// A target renamed in the hunk of its grown cmdline is no pair of the old
// one: the cmdline is read as before.
TEST(WeakensInputs, ARenamedTargetWithAGrownCmdlineKeepsItsFinding) {
  std::string before =
      CmdlineTarget(false, "stress_ops=60 ", "stress_fsx_ops=600");
  std::string after = absl::StrReplaceAll(
      CmdlineTarget(false, "stress_ops=250 ", "stress_fsx_ops=2500"),
      {{"\"t\"", "\"u\""}});
  EXPECT_EQ(FindingsOf(SameTargetReport(
                before, after,
                absl::StrCat("@@ -2,3 +2,3 @@\n-    name = \"t\",\n",
                             "-    cmdline = (\"stress_ops=60 \" +\n",
                             "-               \"stress_fsx_ops=600\"),\n",
                             "+    name = \"u\",\n",
                             "+    cmdline = (\"stress_ops=250 \" +\n",
                             "+               \"stress_fsx_ops=2500\"),\n"),
                {})),
            Printed(false, "stress_fsx_ops=600", "stress_fsx_ops=2500"));
}

// A value with a variable in it is not read: today's rule. Only the second
// line is judged (it is the line that ends the attribute), and it is the one
// grown: the first line, with the variable, is the same on both sides.
TEST(WeakensInputs, ALineThatIsNoPlainCmdlineKeepsItsFinding) {
  std::string before =
      "qemu_test(\n    name = \"t\",\n    cmdline = (prefix + \"stress_ops=60 "
      "\" +\n"
      "               \"stress_fsx_ops=600\"),\n)\n";
  std::string after =
      "qemu_test(\n    name = \"t\",\n    cmdline = (prefix + \"stress_ops=60 "
      "\" +\n"
      "               \"stress_fsx_ops=2500\"),\n)\n";
  EXPECT_EQ(
      FindingsOf(SameTargetReport(before, after,
                                  "@@ -4 +4 @@\n"
                                  "-               \"stress_fsx_ops=600\"),\n"
                                  "+               \"stress_fsx_ops=2500\"),\n",
                                  {})),
      "  changed expected value at t/BUILD.bazel:4\n"
      "    -                \"stress_fsx_ops=600\"),\n"
      "    +                \"stress_fsx_ops=2500\"),\n");
}

// The check does not parse the guests' readers, so the words are read in
// order and a list element is a plain name: `=` in it could make a word.
TEST(WeakensInputs, AnElementThatHoldsAnEqualsSignIsAFinding) {
  EXPECT_EQ(
      CmdlineFindingText(false, "dcfs_ace_seed=1 ",
                         "dcfs_ace_kinds=mixed dcfs_ace_count=120",
                         "dcfs_ace_seed=1 ",
                         "dcfs_ace_kinds=mixed dcfs_ace_count=120,"
                         "dcfs_ace_count=1"),
      Printed(false, "dcfs_ace_kinds=mixed dcfs_ace_count=120",
              "dcfs_ace_kinds=mixed dcfs_ace_count=120,dcfs_ace_count=1"));
  EXPECT_EQ(
      CmdlineFindingText(false, "dcfs_ace_seed=1 ",
                         "dcfs_ace_kinds=mixed,a=b dcfs_ace_count=20",
                         "dcfs_ace_seed=1 ",
                         "dcfs_ace_kinds=mixed,a=b,one dcfs_ace_count=20"),
      Printed(false, "dcfs_ace_kinds=mixed,a=b dcfs_ace_count=20",
              "dcfs_ace_kinds=mixed,a=b,one dcfs_ace_count=20"));
}

TEST(WeakensInputs, AReorderOfTheWordsIsAFinding) {
  EXPECT_EQ(CmdlineFindingText(false, "dcfs_ace_seed=1 ",
                               "dcfs_ace_kinds=mixed dcfs_ace_count=20",
                               "dcfs_ace_seed=1 ",
                               "dcfs_ace_count=20 dcfs_ace_kinds=mixed"),
            Printed(false, "dcfs_ace_kinds=mixed dcfs_ace_count=20",
                    "dcfs_ace_count=20 dcfs_ace_kinds=mixed"));
}

// An empty list means every case to the consumers of the three keys, so an
// empty list or element is no list that gains.
TEST(WeakensInputs, AnEmptyListOrElementIsAFinding) {
  EXPECT_EQ(CmdlineFindingText(false, "dcfs_ace_seed=1 ", "dcfs_pynfs_codes=",
                               "dcfs_ace_seed=1 ", "dcfs_pynfs_codes=,LOCK1"),
            Printed(false, "dcfs_pynfs_codes=", "dcfs_pynfs_codes=,LOCK1"));
  EXPECT_EQ(CmdlineFindingText(false, "dcfs_ace_seed=1 ", "dcfs_pynfs_codes=",
                               "dcfs_ace_seed=1 ", "dcfs_pynfs_codes=LOCK1"),
            Printed(false, "dcfs_pynfs_codes=", "dcfs_pynfs_codes=LOCK1"));
  EXPECT_EQ(CmdlineFindingText(false, "dcfs_ace_seed=1 ", "dcfs_ace_kinds=one,",
                               "dcfs_ace_seed=1 ", "dcfs_ace_kinds=one,,pair"),
            Printed(false, "dcfs_ace_kinds=one,", "dcfs_ace_kinds=one,,pair"));
  EXPECT_EQ(CmdlineFindingText(false, "dcfs_ace_seed=1 ", "dcfs_ace_kinds=one",
                               "dcfs_ace_seed=1 ", "dcfs_ace_kinds=one,pair,"),
            Printed(false, "dcfs_ace_kinds=one", "dcfs_ace_kinds=one,pair,"));
}

TEST(WeakensInputs, AListKeyAddedToACmdlineIsAFinding) {
  EXPECT_EQ(CmdlineFindingText(false, "dcfs_ace_seed=1 ", "dcfs_ace_count=20",
                               "dcfs_ace_seed=1 ",
                               "dcfs_ace_count=20 dcfs_pynfs_codes=LOCK1"),
            Printed(false, "dcfs_ace_count=20",
                    "dcfs_ace_count=20 dcfs_pynfs_codes=LOCK1"));
}

// fsstress reads -n with atoi into an int and fsx's getnum reads a leading
// 0 as octal: a value past INT32_MAX or with a leading zero is no growth.
TEST(WeakensInputs, AGrownValueOutsideAnIntOrWithALeadingZeroIsAFinding) {
  EXPECT_EQ(CmdlineFindingText(false, "stress_fsx_ops=600 ", "stress_ops=60",
                               "stress_fsx_ops=600 ", "stress_ops=2147483647"),
            "");
  EXPECT_EQ(CmdlineFindingText(false, "stress_fsx_ops=600 ", "stress_ops=60",
                               "stress_fsx_ops=600 ",
                               "stress_ops=2305843009213693999"),
            Printed(false, "stress_ops=60", "stress_ops=2305843009213693999"));
  EXPECT_EQ(CmdlineFindingText(false, "stress_fsx_ops=600 ", "stress_ops=60",
                               "stress_fsx_ops=600 ", "stress_ops=2147483648"),
            Printed(false, "stress_ops=60", "stress_ops=2147483648"));
  EXPECT_EQ(
      CmdlineFindingText(false, "stress_fsx_ops=600 ", "stress_ops=2147483648",
                         "stress_fsx_ops=600 ", "stress_ops=2147483649"),
      Printed(false, "stress_ops=2147483648", "stress_ops=2147483649"));
  EXPECT_EQ(CmdlineFindingText(false, "stress_fsx_ops=600 ", "stress_ops=60",
                               "stress_fsx_ops=600 ", "stress_ops=0700"),
            Printed(false, "stress_ops=60", "stress_ops=0700"));
  EXPECT_EQ(CmdlineFindingText(false, "stress_fsx_ops=600 ", "stress_ops=060",
                               "stress_fsx_ops=600 ", "stress_ops=250"),
            Printed(false, "stress_ops=060", "stress_ops=250"));
  EXPECT_EQ(CmdlineFindingText(false, "stress_fsx_ops=600 ", "stress_ops=0",
                               "stress_fsx_ops=600 ", "stress_ops=250"),
            "");
}

// The characters of an element, and a word that has a value on one side only.
TEST(WeakensInputs, AnElementOfThePlainCharactersIsFreeAndAnyOtherIsNot) {
  EXPECT_EQ(
      CmdlineFindingText(false, "dcfs_ace_seed=1 ", "dcfs_ace_kinds=a_b-c.d:E9",
                         "dcfs_ace_seed=1 ", "dcfs_ace_kinds=a_b-c.d:E9,one"),
      "");
  EXPECT_EQ(CmdlineFindingText(false, "dcfs_ace_seed=1 ", "dcfs_ace_kinds=a/b",
                               "dcfs_ace_seed=1 ", "dcfs_ace_kinds=a/b,one"),
            Printed(false, "dcfs_ace_kinds=a/b", "dcfs_ace_kinds=a/b,one"));
}

TEST(WeakensInputs, AWordThatGainsOrLosesItsValueIsAFinding) {
  EXPECT_EQ(CmdlineFindingText(false, "stress_fsx_ops=600 ", "stress_ops",
                               "stress_fsx_ops=600 ", "stress_ops=250"),
            Printed(false, "stress_ops", "stress_ops=250"));
  EXPECT_EQ(CmdlineFindingText(false, "stress_fsx_ops=600 ", "stress_ops=60",
                               "stress_fsx_ops=600 ", "stress_ops"),
            Printed(false, "stress_ops=60", "stress_ops"));
  EXPECT_EQ(CmdlineFindingText(false, "stress_fsx_ops=600 ", "stress_ops=",
                               "stress_fsx_ops=600 ", "stress_ops=250"),
            Printed(false, "stress_ops=", "stress_ops=250"));
  EXPECT_EQ(CmdlineFindingText(false, "stress_fsx_ops=600 ", "stress_ops=60",
                               "stress_fsx_ops=600 ", "stress_ops=12345678901"),
            Printed(false, "stress_ops=60", "stress_ops=12345678901"));
}

TEST(WeakensInputs, TheTableInForceNamesTheInputsItClaims) {
  InputKeys keys = InputKeysOf(WeakensInputKeyTable());
  EXPECT_EQ(keys.size(), 6);
  EXPECT_EQ(keys.at("stress_ops"), InputDirection::kGrows);
  EXPECT_EQ(keys.at("stress_fsx_ops"), InputDirection::kGrows);
  EXPECT_EQ(keys.at("dcfs_ace_count"), InputDirection::kGrows);
  EXPECT_EQ(keys.at("dcfs_ace_kinds"), InputDirection::kGains);
  EXPECT_EQ(keys.at("dcfs_ace_sequences"), InputDirection::kGains);
  EXPECT_EQ(keys.at("dcfs_pynfs_codes"), InputDirection::kGains);
}

TEST(WeakensInputs, TheAceCountGrowsFreelyAndShrinksAsAFinding) {
  EXPECT_EQ(
      CmdlineFindingText(false, "dcfs_ace_kinds=mixed ", "dcfs_ace_count=20",
                         "dcfs_ace_kinds=mixed ", "dcfs_ace_count=120"),
      "");
  EXPECT_EQ(
      CmdlineFindingText(true, "dcfs_ace_kinds=mixed ", "dcfs_ace_count=120",
                         "dcfs_ace_kinds=mixed ", "dcfs_ace_count=20"),
      Printed(true, "dcfs_ace_count=120", "dcfs_ace_count=20"));
}

TEST(WeakensInputs, ThePynfsCodesGainFreelyAndLoseAsAFinding) {
  EXPECT_EQ(CmdlineFindingText(
                false, "dcfs_pynfs_count=1 ", "dcfs_pynfs_codes=LOCK1,LOCK3",
                "dcfs_pynfs_count=1 ", "dcfs_pynfs_codes=LOCK3,LOCK1,LKT2f"),
            "");
  EXPECT_EQ(
      CmdlineFindingText(true, "dcfs_pynfs_count=1 ",
                         "dcfs_pynfs_codes=LOCK1,LOCK3", "dcfs_pynfs_count=1 ",
                         "dcfs_pynfs_codes=LOCK1"),
      Printed(true, "dcfs_pynfs_codes=LOCK1,LOCK3", "dcfs_pynfs_codes=LOCK1"));
}

// A list before the cmdline in the same call does not hide it.
TEST(WeakensInputs, ACmdlineAfterAListOfItsTargetIsRead) {
  std::string before =
      "qemu_test(\n    name = \"t\",\n    tags = [\n        \"x\",\n    ],\n"
      "    cmdline = (\"stress_ops=60 \" +\n"
      "               \"stress_fsx_ops=600\"),\n)\n";
  std::string after =
      absl::StrReplaceAll(before, {{"=60", "=250"}, {"=600", "=2500"}});
  EXPECT_EQ(FindingsOf(SameTargetReport(
                before, after,
                "@@ -6,2 +6,2 @@\n-    cmdline = (\"stress_ops=60 \" +\n"
                "-               \"stress_fsx_ops=600\"),\n"
                "+    cmdline = (\"stress_ops=250 \" +\n"
                "+               \"stress_fsx_ops=2500\"),\n",
                {})),
            "");
}

// ---- Assertion statements (F1595) ----

using Lines = std::vector<std::string>;

// The lines of `text`.
Lines SplitLines(const std::string &text) {
  Lines lines = absl::StrSplit(text, '\n');
  if (!lines.empty() && lines.back().empty()) lines.pop_back();
  return lines;
}

// The lengths of the longest common subsequences of the tails of `a` and `b`.
using CommonTable = std::vector<std::vector<size_t>>;

CommonTable CommonLines(const Lines &a, const Lines &b) {
  CommonTable common(a.size() + 1, std::vector<size_t>(b.size() + 1));
  for (size_t i = a.size(); i-- > 0;) {
    for (size_t j = b.size(); j-- > 0;) {
      common[i][j] = a[i] == b[j]
                         ? common[i + 1][j + 1] + 1
                         : std::max(common[i + 1][j], common[i][j + 1]);
    }
  }
  return common;
}

// The hunk that starts at the lines `a[i]` and `b[j]`, which differ: it ends
// at the next line the two share; `i` and `j` are moved to it.
std::string NextHunk(const Lines &a, const Lines &b, const CommonTable &common,
                     size_t &i, size_t &j) {
  auto shared = [&] { return i < a.size() && j < b.size() && a[i] == b[j]; };
  size_t old_at = i;
  size_t new_at = j;
  std::string removed;
  std::string added;
  while ((i < a.size() || j < b.size()) && !shared()) {
    if (j == b.size() ||
        (i < a.size() && common[i + 1][j] >= common[i][j + 1])) {
      absl::StrAppend(&removed, "-", a[i++], "\n");
    } else {
      absl::StrAppend(&added, "+", b[j++], "\n");
    }
  }
  size_t old_count = i - old_at;
  size_t new_count = j - new_at;
  return absl::StrCat("@@ -", old_count == 0 ? old_at : old_at + 1, ",",
                      old_count, " +", new_count == 0 ? new_at : new_at + 1,
                      ",", new_count, " @@\n", removed, added);
}

// A -U0 diff of `path` from `before` to `after`, as git prints it: the lines
// the two share, found by a longest common subsequence, are context; each run
// of the others is a hunk.
std::string UnifiedDiff(std::string_view path, const std::string &before,
                        const std::string &after) {
  Lines a = SplitLines(before);
  Lines b = SplitLines(after);
  CommonTable common = CommonLines(a, b);
  std::string diff = absl::StrCat("diff --git a/", path, " b/", path,
                                  "\n--- a/", path, "\n+++ b/", path, "\n");
  size_t i = 0;
  size_t j = 0;
  while (i < a.size() || j < b.size()) {
    if (i < a.size() && j < b.size() && a[i] == b[j]) {
      ++i;
      ++j;
    } else {
      absl::StrAppend(&diff, NextHunk(a, b, common, i, j));
    }
  }
  return diff;
}

// The findings of a commit that changes `path` from `before` to `after`, as
// the report prints them: empty when there are none.
std::string ReportText(std::vector<WeakensFinding> findings) {
  if (findings.empty()) return "";
  WeakensReport report{.first = kFirst, .last = kLast};
  report.commits.push_back({.id = kLast, .findings = std::move(findings)});
  std::string text = FormatWeakensReport(report);
  text.erase(0, text.find("commit ") + 1);
  text.erase(0, text.find('\n') + 1);
  return text.substr(0, FindingsEnd(text));
}

std::string StatementReport(std::string_view path, const std::string &before,
                            const std::string &after) {
  return ReportText(
      FindingsOf(UnifiedDiff(path, before, after), before, after));
}

constexpr char kCc[] = "dcfs/foo_test.cc";
constexpr char kPy[] = "tools/foo_test.py";

// The text of one changed statement in case P.U of a C++ test, from the
// statement `from` to `to` (each a line with its indentation).
std::string CaseChange(const std::string &from, const std::string &to) {
  return StatementReport(kCc, absl::StrCat("TEST(P, U) {\n", from, "\n}\n"),
                         absl::StrCat("TEST(P, U) {\n", to, "\n}\n"));
}

// What the report says of a changed statement of P.U at line 2.
std::string ChangedText(const std::string &from, const std::string &to) {
  return absl::StrCat("  changed expected value at dcfs/foo_test.cc:2\n    - ",
                      from, "\n    + ", to, "\n");
}

// What the report says of a statement P.U lost at line 2.
std::string RemovedText(const std::string &from) {
  return absl::StrCat(
      "  removed assertion at dcfs/foo_test.cc:2 in P.U\n    - ", from, "\n");
}

// Input 1: a statement lost from one case does not pair with a changed one
// of another.
TEST(WeakensStatements,
     AStatementLostFromACaseDoesNotPairWithAnotherCasesChange) {
  EXPECT_EQ(StatementReport(kCc,
                            "TEST(P, U) {\n"
                            "  EXPECT_EQ(y, 5);\n"
                            "}\n"
                            "TEST(P, V) {\n"
                            "  EXPECT_TRUE(ok);\n"
                            "}\n",
                            "TEST(P, U) {\n"
                            "}\n"
                            "TEST(P, V) {\n"
                            "  EXPECT_TRUE(ok);\n"
                            "  EXPECT_EQ(y, 6);\n"
                            "}\n"),
            "  removed assertion at dcfs/foo_test.cc:2 in P.U\n"
            "    -   EXPECT_EQ(y, 5);\n");
}

// Input 2: a hunk that only inserts into a wrapped assertion changes it.
TEST(WeakensStatements, AnInsertionIntoAWrappedAssertionIsAFinding) {
  EXPECT_EQ(StatementReport(kCc,
                            "TEST(P, U) {\n"
                            "  EXPECT_TRUE(\n"
                            "      n <= 100);\n"
                            "}\n",
                            "TEST(P, U) {\n"
                            "  EXPECT_TRUE(\n"
                            "      true ||\n"
                            "      n <= 100);\n"
                            "}\n"),
            "  changed expected value at dcfs/foo_test.cc:2\n"
            "    -   EXPECT_TRUE(\n"
            "            n <= 100);\n"
            "    +   EXPECT_TRUE(\n"
            "            true ||\n"
            "            n <= 100);\n");
}

// Input 3: a continuation line that changes in a hunk that also starts an
// assertion is judged, next to a free change.
TEST(WeakensStatements, AContinuationChangeBesideAFreeChangeIsAFinding) {
  EXPECT_EQ(StatementReport(kCc,
                            "TEST(P, U) {\n"
                            "  EXPECT_EQ(y, 5);\n"
                            "  EXPECT_LE(Count(),\n"
                            "            5);\n"
                            "}\n",
                            "TEST(P, U) {\n"
                            "  EXPECT_EQ(y, 6);\n"
                            "  EXPECT_LE(Count(),\n"
                            "            6);\n"
                            "}\n"),
            "  changed expected value at dcfs/foo_test.cc:3\n"
            "    -   EXPECT_LE(Count(),\n"
            "                  5);\n"
            "    +   EXPECT_LE(Count(),\n"
            "                  6);\n");
}

// Input 4: an assertion that stays as context while its case ends above it.
TEST(WeakensStatements, AnAssertionLeftBehindByAClosingBraceIsLost) {
  EXPECT_EQ(StatementReport(kCc,
                            "TEST(P, U) {\n"
                            "  Setup();\n"
                            "  EXPECT_EQ(y, 5);\n"
                            "}\n",
                            "TEST(P, U) {\n"
                            "  Setup();\n"
                            "}\n"
                            "void Helper() {\n"
                            "  EXPECT_EQ(y, 5);\n"
                            "}\n"),
            "  removed assertion at dcfs/foo_test.cc:3 in P.U\n"
            "    -   EXPECT_EQ(y, 5);\n");
}

// The same on a declaration line that is re-added.
TEST(WeakensStatements, AnAssertionOnARedeclaredLineIsLost) {
  EXPECT_EQ(StatementReport(kCc, "TEST(P, A) { EXPECT_EQ(y, 5); }\n",
                            "TEST(P, A) {}\n"),
            "  removed assertion at dcfs/foo_test.cc:1 in P.A\n"
            "    - TEST(P, A) { EXPECT_EQ(y, 5); }\n");
}

// Input 5: a statement moved out of a fixture's SetUp into a helper that
// nothing calls.
TEST(WeakensStatements, AStatementMovedOutOfSetUpIsLost) {
  EXPECT_EQ(StatementReport(kCc,
                            "class F : public ::testing::Test {\n"
                            "  void SetUp() override {\n"
                            "    EXPECT_EQ(y, 5);\n"
                            "  }\n"
                            "};\n",
                            "class F : public ::testing::Test {\n"
                            "  void SetUp() override {\n"
                            "  }\n"
                            "};\n"
                            "void Unused() {\n"
                            "  EXPECT_EQ(y, 5);\n"
                            "}\n"),
            "  removed assertion at dcfs/foo_test.cc:3 in F::SetUp\n"
            "    -     EXPECT_EQ(y, 5);\n");
}

// A statement moved to another case is lost from the case that had it.
TEST(WeakensStatements, AStatementMovedToAnotherCaseIsLost) {
  EXPECT_EQ(StatementReport(kCc,
                            "TEST(P, A) {\n"
                            "  Use();\n"
                            "  EXPECT_EQ(y, 5);\n"
                            "}\n",
                            "TEST(P, A) {\n"
                            "  Use();\n"
                            "}\n"
                            "TEST(P, B) {\n"
                            "  EXPECT_EQ(y, 5);\n"
                            "}\n"),
            "  removed assertion at dcfs/foo_test.cc:3 in P.A\n"
            "    -   EXPECT_EQ(y, 5);\n");
}

// What the F1595 row lists, one rewrite of an exact expectation each.
TEST(WeakensStatements, TheRewritesOfTheRowAreFindings) {
  EXPECT_EQ(CaseChange("  EXPECT_EQ(y, \"a\");",
                       "  EXPECT_THAT(y, HasSubstr(\"a\"));"),
            ChangedText("  EXPECT_EQ(y, \"a\");",
                        "  EXPECT_THAT(y, HasSubstr(\"a\"));"));
  EXPECT_EQ(
      CaseChange("  EXPECT_THAT(y, Eq(5));", "  EXPECT_THAT(y, Ge(5));"),
      ChangedText("  EXPECT_THAT(y, Eq(5));", "  EXPECT_THAT(y, Ge(5));"));
  EXPECT_EQ(CaseChange("  EXPECT_THAT(y, ElementsAre(1, 2));",
                       "  EXPECT_THAT(y, UnorderedElementsAre(1, 2));"),
            ChangedText("  EXPECT_THAT(y, ElementsAre(1, 2));",
                        "  EXPECT_THAT(y, UnorderedElementsAre(1, 2));"));
  EXPECT_EQ(CaseChange("  EXPECT_EQ(y, 5);", "  EXPECT_THAT(y, Ge(5));"),
            ChangedText("  EXPECT_EQ(y, 5);", "  EXPECT_THAT(y, Ge(5));"));
  EXPECT_EQ(CaseChange("  EXPECT_CALL(m, F()).Times(1);",
                       "  EXPECT_CALL(m, F()).Times(AnyNumber());"),
            ChangedText("  EXPECT_CALL(m, F()).Times(1);",
                        "  EXPECT_CALL(m, F()).Times(AnyNumber());"));
  EXPECT_EQ(
      CaseChange("  EXPECT_EQ(y, 5);", "  EXPECT_TRUE(y == 5 || y == 6);"),
      ChangedText("  EXPECT_EQ(y, 5);", "  EXPECT_TRUE(y == 5 || y == 6);"));
  EXPECT_EQ(CaseChange("  EXPECT_EQ(y, 5);", "  EXPECT_EQ(Clamp(y), 5);"),
            ChangedText("  EXPECT_EQ(y, 5);", "  EXPECT_EQ(Clamp(y), 5);"));
  EXPECT_EQ(CaseChange("  EXPECT_EQ(y, 5);", "  EXPECT_EQ(x, 5);"),
            ChangedText("  EXPECT_EQ(y, 5);", "  EXPECT_EQ(x, 5);"));
  EXPECT_EQ(CaseChange("  EXPECT_EQ(y, 5);", "  if (y) EXPECT_EQ(y, 5);"),
            ChangedText("  EXPECT_EQ(y, 5);", "  if (y) EXPECT_EQ(y, 5);"));
}

// The same, with the assertion replaced by nothing, a cast, a comment or a
// condition around it, and a deleted EXPECT_CALL.
TEST(WeakensStatements, ALostAssertionOfTheRowIsAFinding) {
  EXPECT_EQ(CaseChange("  EXPECT_EQ(y, 5);", "  (void)y;"),
            RemovedText("  EXPECT_EQ(y, 5);"));
  EXPECT_EQ(CaseChange("  EXPECT_EQ(y, 5);", "  // y is 5"),
            RemovedText("  EXPECT_EQ(y, 5);"));
  EXPECT_EQ(CaseChange("  EXPECT_CALL(m, F()).Times(1);", "  Use();"),
            RemovedText("  EXPECT_CALL(m, F()).Times(1);"));
  EXPECT_EQ(
      CaseChange("  EXPECT_EQ(y, 5);", "  if (y) {\n    EXPECT_EQ(y, 5);\n  }"),
      ChangedText("  EXPECT_EQ(y, 5);", "    EXPECT_EQ(y, 5);"));
}

// What stays a finding as it was: a bound widened, EQ to GE, a disabled
// case, a rename.
TEST(WeakensStatements, WhatWasAFindingStaysOne) {
  EXPECT_EQ(
      CaseChange("  EXPECT_NEAR(y, 1.0, 0.1);", "  EXPECT_NEAR(y, 1.0, 0.5);"),
      ChangedText("  EXPECT_NEAR(y, 1.0, 0.1);",
                  "  EXPECT_NEAR(y, 1.0, 0.5);"));
  EXPECT_EQ(CaseChange("  EXPECT_EQ(y, 5);", "  EXPECT_GE(y, 5);"),
            ChangedText("  EXPECT_EQ(y, 5);", "  EXPECT_GE(y, 5);"));
  EXPECT_EQ(StatementReport(kCc, "TEST(P, U) {\n  EXPECT_EQ(y, 5);\n}\n",
                            "TEST(P, DISABLED_U) {\n  EXPECT_EQ(y, 5);\n}\n"),
            "  deleted test case: P.U at dcfs/foo_test.cc:1\n"
            "    - TEST(P, U) {\n");
}

// A literal change of an EQ stays free in one case.
TEST(WeakensStatements, ALiteralChangeInOneCaseIsFree) {
  EXPECT_EQ(CaseChange("  EXPECT_EQ(y, 5);", "  EXPECT_EQ(y, 6);"), "");
  EXPECT_EQ(CaseChange("  EXPECT_STREQ(s, \"a\");", "  EXPECT_EQ(s, \"b\");"),
            "");
  EXPECT_EQ(CaseChange("  EXPECT_TRUE(y);", "  EXPECT_FALSE(y);"), "");
}

// Each equivalence, both ways, is free; one differing argument is not.
TEST(WeakensStatements, TheEquivalencesAreFreeInBothDirections) {
  for (const auto &[a, b] : std::vector<std::pair<std::string, std::string>>{
           {"  EXPECT_EQ(a, b);", "  EXPECT_THAT(a, Eq(b));"},
           {"  EXPECT_STREQ(a, b);", "  EXPECT_THAT(a, StrEq(b));"},
           {"  EXPECT_TRUE(x.ok());", "  EXPECT_THAT(x, IsOk());"},
           {"  EXPECT_TRUE(f(1).ok());", "  EXPECT_THAT(f(1), IsOk());"},
           {"  ASSERT_GE(a, b);", "  EXPECT_GE(a, b);"},
           {"  ASSERT_EQ(a, b);", "  EXPECT_THAT(a, Eq(b));"}}) {
    EXPECT_EQ(CaseChange(a, b), "") << a << " to " << b;
    EXPECT_EQ(CaseChange(b, a), "") << b << " to " << a;
  }
  EXPECT_EQ(CaseChange("  EXPECT_EQ(a, b);", "  EXPECT_THAT(a, Eq(c));"),
            ChangedText("  EXPECT_EQ(a, b);", "  EXPECT_THAT(a, Eq(c));"));
  EXPECT_EQ(CaseChange("  EXPECT_THAT(x, IsOk());", "  EXPECT_TRUE(y.ok());"),
            ChangedText("  EXPECT_THAT(x, IsOk());", "  EXPECT_TRUE(y.ok());"));
  EXPECT_EQ(CaseChange("  EXPECT_TRUE(a || b.ok());",
                       "  EXPECT_THAT(a || b, IsOk());"),
            ChangedText("  EXPECT_TRUE(a || b.ok());",
                        "  EXPECT_THAT(a || b, IsOk());"));
  EXPECT_EQ(CaseChange("  ASSERT_GE(a, b);", "  EXPECT_GE(a, c);"),
            ChangedText("  ASSERT_GE(a, b);", "  EXPECT_GE(a, c);"));
}

// Layout is no change: a re-wrapped, re-indented or commented statement, and
// a statement that moved within its function.
TEST(WeakensStatements, LayoutAndAMoveWithinTheFunctionAreFree) {
  EXPECT_EQ(StatementReport(kCc,
                            "TEST(P, U) {\n"
                            "  EXPECT_THAT(f(1, 2), ElementsAre(1,2));\n"
                            "  EXPECT_EQ(a, 1);\n"
                            "  EXPECT_EQ(b, 2);\n"
                            "}\n",
                            "TEST(P, U) {\n"
                            "  EXPECT_EQ(b, 2);\n"
                            "      EXPECT_THAT(\n"
                            "          f(1, 2),  // the pair\n"
                            "          ElementsAre(1, 2));\n"
                            "  EXPECT_EQ(a, 1);\n"
                            "}\n"),
            "");
}

// A repeated statement counts: removing one of two equal ones is a finding.
TEST(WeakensStatements, OneOfTwoEqualStatementsIsAFinding) {
  EXPECT_EQ(StatementReport(kCc,
                            "TEST(P, U) {\n  EXPECT_GE(y, 5);\n"
                            "  EXPECT_GE(y, 5);\n}\n",
                            "TEST(P, U) {\n  EXPECT_GE(y, 5);\n}\n"),
            "  removed assertion at dcfs/foo_test.cc:3 in P.U\n"
            "    -   EXPECT_GE(y, 5);\n");
}

// A table row or a dict row is no assertion.
TEST(WeakensStatements, ARemovedTableRowIsNoRemovedAssertion) {
  EXPECT_EQ(StatementReport(kCc,
                            "const char *kRows[] = {\n  \"a\",\n  \"b\",\n};\n"
                            "TEST(P, U) {\n  Use(kRows);\n}\n",
                            "const char *kRows[] = {\n  \"a\",\n};\n"
                            "TEST(P, U) {\n  Use(kRows);\n}\n"),
            "");
  EXPECT_EQ(StatementReport(kPy,
                            "def test_a(self):\n"
                            "    want = {\n        'a': 1,\n        'b': 2,\n"
                            "    }\n    use(want)\n",
                            "def test_a(self):\n"
                            "    want = {\n        'a': 1,\n    }\n"
                            "    use(want)\n"),
            "");
}

// A case that disappears is one finding, whatever it asserted.
TEST(WeakensStatements, ADeletedCaseIsOneFinding) {
  EXPECT_EQ(StatementReport(kCc,
                            "TEST(P, U) {\n  EXPECT_EQ(y, 5);\n"
                            "  EXPECT_EQ(z, 5);\n}\n"
                            "TEST(P, V) {\n  EXPECT_EQ(y, 5);\n}\n",
                            "TEST(P, V) {\n  EXPECT_EQ(y, 5);\n}\n"),
            "  deleted test case: P.U at dcfs/foo_test.cc:1\n"
            "    - TEST(P, U) {\n");
}

// A helper that disappears loses its statements one by one.
TEST(WeakensStatements, ADeletedHelperLosesItsStatements) {
  EXPECT_EQ(StatementReport(kCc,
                            "void Check() {\n  EXPECT_EQ(y, 5);\n}\n"
                            "TEST(P, U) {\n  Use();\n}\n",
                            "TEST(P, U) {\n  Use();\n}\n"),
            "  removed assertion at dcfs/foo_test.cc:2 in Check\n"
            "    -   EXPECT_EQ(y, 5);\n");
}

// The Python rewrites of the row.
TEST(WeakensStatements, PythonRewritesAreFindings) {
  auto change = [](const std::string &from, const std::string &to) {
    return StatementReport(kPy, absl::StrCat("def test_a(self):\n", from, "\n"),
                           absl::StrCat("def test_a(self):\n", to, "\n"));
  };
  EXPECT_EQ(change("    self.assertEqual(got, 5)", "    self.assertIn(5, got)"),
            "  changed expected value at tools/foo_test.py:2\n"
            "    -     self.assertEqual(got, 5)\n"
            "    +     self.assertIn(5, got)\n");
  EXPECT_EQ(change("    self.assertEqual(got, 5)", "    pass"),
            "  removed assertion at tools/foo_test.py:2 in test_a\n"
            "    -     self.assertEqual(got, 5)\n");
  EXPECT_EQ(change("    self.assertEqual(got, 5)", "    assert got\n    pass"),
            "  changed expected value at tools/foo_test.py:2\n"
            "    -     self.assertEqual(got, 5)\n"
            "    +     assert got\n");
  EXPECT_EQ(
      change("    self.assertEqual(got, 5)", "    self.assertEqual(got, 6)"),
      "");
  EXPECT_EQ(
      change("    assert got == 5, 'five'", "    assert got == 6, 'five'"), "");
  EXPECT_EQ(change("    assert got == 5, \\\n        'five'",
                   "    assert got == 5, 'five'"),
            "");
  EXPECT_EQ(change("    if x:\n        self.assertEqual(got, 5)",
                   "    if y:\n        self.assertEqual(got, 5)"),
            "  changed expected value at tools/foo_test.py:3\n"
            "    -         self.assertEqual(got, 5)\n"
            "    +         self.assertEqual(got, 5)\n");
  EXPECT_EQ(change("    self.assertEqual(got, 5)",
                   "    if y: self.assertEqual(got, 5)"),
            "  changed expected value at tools/foo_test.py:2\n"
            "    -     self.assertEqual(got, 5)\n"
            "    +     if y: self.assertEqual(got, 5)\n");
}

// The reader's view of a C++ file: where a statement belongs.
TEST(WeakensStatements, ACppStatementBelongsToItsOutermostFunction) {
  // A statement in a lambda is its case's, and moving it out of the lambda
  // changes it: the lambda may never run.
  EXPECT_EQ(StatementReport(kCc,
                            "TEST_P(P, U) {\n"
                            "  auto check = [&] {\n"
                            "    EXPECT_EQ(y, 5);\n"
                            "  };\n"
                            "  check();\n"
                            "}\n",
                            "TEST_P(P, U) {\n"
                            "  EXPECT_EQ(y, 5);\n"
                            "  auto check = [&] {};\n"
                            "  check();\n"
                            "}\n"),
            "  changed expected value at dcfs/foo_test.cc:3\n"
            "    -     EXPECT_EQ(y, 5);\n"
            "    +   EXPECT_EQ(y, 5);\n");
}

// Classes, namespaces and templates qualify and separate functions.
TEST(WeakensStatements, ClassesAndNamespacesKeyTheirMethods) {
  std::string before =
      "namespace a {\n"
      "namespace {\n"
      "template <typename T>\n"
      "struct S {\n"
      "  void Run(int x = {}) const {\n"
      "    EXPECT_EQ(x, 5);\n"
      "  }\n"
      "};\n"
      "}  // namespace\n"
      "}  // namespace a\n"
      "extern \"C\" {\n"
      "void C() {\n"
      "}\n"
      "}\n"
      "inline namespace v1 {\n"
      "class K {\n"
      "  K() : n_{1}, m_(2) {\n"
      "    EXPECT_EQ(n_, 1);\n"
      "  }\n"
      "  void Run() {\n"
      "  }\n"
      "  int n_;\n"
      "  int m_;\n"
      "};\n"
      "}\n"
      "enum class E { kA = 1 };\n"
      "std::vector<int> v = {1, 2};\n"
      "auto lambda = [](int x) {\n"
      "  return x;\n"
      "};\n";
  // The statement of S::Run moves to K::Run: it is lost from S::Run (a
  // namespace gives no part of the key).
  std::string after = absl::StrReplaceAll(
      before, {{"    EXPECT_EQ(x, 5);\n", ""},
               {"  void Run() {\n  }\n",
                "  void Run() {\n    EXPECT_EQ(x, 5);\n  }\n"}});
  EXPECT_EQ(StatementReport(kCc, before, after),
            "  removed assertion at dcfs/foo_test.cc:6 in S::Run\n"
            "    -     EXPECT_EQ(x, 5);\n");
  // The constructor's statement stays free when it only moves within it.
  EXPECT_EQ(
      StatementReport(
          kCc, before,
          absl::StrReplaceAll(before, {{"    EXPECT_EQ(n_, 1);\n",
                                        "    // as before\n    EXPECT_EQ(n_,\n"
                                        "              1);\n"}})),
      "");
}

// Text that only looks like an assertion is none: a comment, a literal, a
// directive's body, a name without a call.
TEST(WeakensStatements, TextThatLooksLikeAnAssertionIsNone) {
  std::string before =
      "#define CHECK_IT(x) \\\n"
      "  EXPECT_EQ(x, 1)\n"
      "TEST(P, U) {\n"
      "  // EXPECT_EQ(y, 5);\n"
      "  const char *s = \"EXPECT_EQ(y, 5);\";\n"
      "  int EXPECT_X = 1;\n"
      "  Use(s, EXPECT_X);\n"
      "}\n";
  std::string after =
      "#define CHECK_IT(x) \\\n"
      "  EXPECT_EQ(x, 2)\n"
      "TEST(P, U) {\n"
      "  Use(s, EXPECT_X);\n"
      "}\n";
  EXPECT_EQ(StatementReport(kCc, before, after), "");
}

// An assertion outside every function is the file's, and a guard that wraps
// a statement in a block changes it.
TEST(WeakensStatements, AStatementOutsideAFunctionBelongsToTheFile) {
  EXPECT_EQ(StatementReport(kCc, "ASSERT_FILE(x);\nTEST(P, U) {\n  Use();\n}\n",
                            "TEST(P, U) {\n  Use();\n}\n"),
            "  removed assertion at dcfs/foo_test.cc:1 in <file>\n"
            "    - ASSERT_FILE(x);\n");
}

TEST(WeakensStatements, APythonStatementBelongsToItsOutermostFunction) {
  std::string before =
      "import unittest\n"
      "\n"
      "# a comment\n"
      "class T(unittest.TestCase):\n"
      "    @decorator\n"
      "    async def test_a(self):\n"
      "        \"\"\"A docstring.\n"
      "        \"\"\"\n"
      "        def inner():\n"
      "            self.assertEqual(1, 2)\n"
      "        with self.assertRaises(E):\n"
      "            run()\n"
      "        inner()\n"
      "\n"
      "    def helper(self):\n"
      "        self.assertTrue(x)\n"
      "\n"
      "self.assertTrue(file_level)\n"
      "assert last";
  // The statement of inner vanishes from test_a (a nested function is its
  // outer's), helper's changes, and the file-level and the last are lost.
  std::string after = absl::StrReplaceAll(
      before,
      {{"            self.assertEqual(1, 2)\n", "            pass\n"},
       {"        self.assertTrue(x)\n", "        self.assertEqual(1, 2)\n"},
       {"self.assertTrue(file_level)\n", ""},
       {"assert last", ""}});
  EXPECT_EQ(StatementReport(kPy, before, after),
            "  removed assertion at tools/foo_test.py:10 in T.test_a\n"
            "    -             self.assertEqual(1, 2)\n"
            "  changed expected value at tools/foo_test.py:16\n"
            "    -         self.assertTrue(x)\n"
            "    +         self.assertEqual(1, 2)\n"
            "  removed assertion at tools/foo_test.py:18 in <file>\n"
            "    - self.assertTrue(file_level)\n"
            "  removed assertion at tools/foo_test.py:19 in <file>\n"
            "    - assert last\n");
}

// Unusual text reads without a stray statement: a closing brace with no
// opening one, names that only start like a keyword, a statement with no
// semicolon, out-of-line and destructor definitions, a lambda at file scope
// and a directive that ends the file.
TEST(WeakensStatements, UnusualCppTextReadsAsItIs) {
  std::string before =
      "}\n"
      "#define X 1\n"
      "struct_t Make() {\n"
      "  int _x = 1;\n"
      "  EXPECT_EQ(_x, 1);\n"
      "}\n"
      "struct Result Make2() {\n"
      "  EXPECT_EQ(Use(), 1);\n"
      "}\n"
      "union U { int a; };\n"
      "class K {\n"
      "  ~K() {\n"
      "    EXPECT_EQ(n_, 1);\n"
      "  }\n"
      "};\n"
      "void K::Out() {\n"
      "  EXPECT_EQ(n_, 2);\n"
      "}\n"
      "[](int x) {\n"
      "};\n"
      "TEST(P, V) {\n"
      "  // EXPECT_EQ(a, b);\n"
      "  Use();\n"
      "}\n"
      "TEST(P, W) {\n"
      "  EXPECT_EQ(z, 1)\n"
      "}\n"
      "TEST(P, Y) {\n"
      "  Use(R\"abcdefghijklmnopqrs(x)\");\n"
      "  Use(R\"a b(x)\");\n"
      "  Use(R\"nopar\");\n"
      "  Use(R\"a)b(x\");\n"
      "}\n"
      "#undef X";
  std::string after =
      absl::StrReplaceAll(before, {{"EXPECT_EQ(_x, 1)", "EXPECT_EQ(_x, 2)"},
                                   {"EXPECT_EQ(n_, 2)", "EXPECT_EQ(n_, 3)"},
                                   {"  // EXPECT_EQ(a, b);\n", ""},
                                   {"EXPECT_EQ(z, 1)", "EXPECT_EQ(z, 2)"}});
  EXPECT_EQ(StatementReport(kCc, before, after), "");
}

// A line of a comment that is removed after the last statement is no
// statement's.
TEST(WeakensStatements, ARemovedCommentAfterAStatementIsNoFinding) {
  EXPECT_EQ(StatementReport(kCc,
                            "TEST(P, U) {\n  EXPECT_EQ(y, 5);\n}\n"
                            "// EXPECT_EQ(a, b);\n",
                            "TEST(P, U) {\n  EXPECT_EQ(y, 5);\n}\n"),
            "");
}

// The equivalence of `x.ok()` and IsOk covers an operand of names, scopes,
// calls and subscripts; other matchers and other arities are plain.
TEST(WeakensStatements, TheEquivalencesReadOperandsAndArities) {
  EXPECT_EQ(CaseChange("  EXPECT_TRUE(a.b::c->d().ok());",
                       "  EXPECT_THAT(a.b::c->d(), IsOk());"),
            "");
  EXPECT_EQ(
      CaseChange("  EXPECT_TRUE(x[0].ok());", "  EXPECT_THAT(x[0], IsOk());"),
      "");
  for (const auto &[from, to] :
       std::vector<std::pair<std::string, std::string>>{
           {"  EXPECT_THAT(a);", "  EXPECT_THAT(b);"},
           {"  EXPECT_TRUE(a, b);", "  EXPECT_TRUE(a, c);"},
           {"  EXPECT_THAT(a, Equals(b));", "  EXPECT_THAT(a, Equals(c));"},
           {"  EXPECT_THAT(a, Eq(b).Foo());", "  EXPECT_THAT(a, Eq(c).Foo());"},
           {"  EXPECT_THAT(a, StrEq(b).Foo());",
            "  EXPECT_THAT(a, StrEq(c).Foo());"}}) {
    EXPECT_EQ(CaseChange(from, to), ChangedText(from, to));
  }
}

// A Python function in a block of the file is keyed by its own name, and a
// mention of an assert method that is no call is no statement.
TEST(WeakensStatements, APythonFunctionInABlockIsKeyedByItsName) {
  std::string before =
      "if True:\n"
      "    def test_a(self):\n"
      "        callback = self.assertEqual\n"
      "        stray = 1 \\ 2\n"
      "        self.assertEqual(1, 1)\n"
      "    def test_b(self):\n"
      "        self.assertEqual(1,";
  EXPECT_EQ(
      StatementReport(kPy, before,
                      absl::StrReplaceAll(before, {{"(1, 1)", "(1, 2)"}})),
      "");
  EXPECT_EQ(
      StatementReport(kPy, before,
                      absl::StrReplaceAll(
                          before, {{"        self.assertEqual(1, 1)\n", ""}})),
      "  removed assertion at tools/foo_test.py:5 in test_a\n"
      "    -         self.assertEqual(1, 1)\n");
}

// The header of a loop over an inline table is judged by its rows: a row
// gained is free, a row lost is a finding, and the loop's own assertions,
// unchanged, say nothing.
TEST(WeakensStatements, ALoopTableGainingARowIsFreeAndLosingOneIsAFinding) {
  std::string two =
      "TEST(P, U) {\n"
      "  for (int c : {1, 2}) {\n"
      "    EXPECT_GT(f(c), 0);\n"
      "  }\n"
      "}\n";
  std::string three = absl::StrReplaceAll(two, {{"{1, 2}", "{1, 2, 3}"}});
  std::string one = absl::StrReplaceAll(two, {{"{1, 2}", "{1}"}});
  EXPECT_EQ(StatementReport(kCc, two, three), "");
  EXPECT_EQ(StatementReport(kCc, two, one),
            "  removed assertion at dcfs/foo_test.cc:2 in P.U\n"
            "    -   for (int c : {1, 2}) {\n");
  std::string py =
      "def test_a(self):\n"
      "    for x in [\"a\", \"b\"]:\n"
      "        self.assertTrue(f(x))\n";
  EXPECT_EQ(
      StatementReport(kPy, py,
                      absl::StrReplaceAll(py, {{"\"b\"]", "\"b\", \"c\"]"}})),
      "");
  EXPECT_EQ(
      StatementReport(kPy, py, absl::StrReplaceAll(py, {{", \"b\"", ""}})),
      "  removed assertion at tools/foo_test.py:2 in test_a\n"
      "    -     for x in [\"a\", \"b\"]:\n");
  // A loop over a name holds no rows, and a new name is a new header.
  std::string named =
      "TEST(P, U) {\n  for (int c : cases) {\n"
      "    EXPECT_GT(f(c), 0);\n  }\n}\n";
  EXPECT_EQ(StatementReport(kCc, named,
                            absl::StrReplaceAll(named, {{"cases", "more"}})),
            "  changed expected value at dcfs/foo_test.cc:2\n"
            "    -   for (int c : cases) {\n"
            "    +   for (int c : more) {\n");
}

// A loop in a test case is judged by its header and rows whether or not its
// body holds an assertion: a helper it calls may assert, so a row lost, a
// table emptied or a bound made zero loosens the case. In a helper function
// a loop with no assertion in it is no finding.
TEST(WeakensStatements, ALoopInATestCaseIsJudgedWhateverItsBodyHolds) {
  std::string braced =
      "TEST(P, U) {\n"
      "  for (int c : {1, 2}) {\n"
      "    Check(c);\n"
      "  }\n"
      "}\n";
  std::string braceless =
      "TEST(P, U) {\n"
      "  for (int c : {1, 2}) Check(c);\n"
      "}\n";
  EXPECT_EQ(
      StatementReport(kCc, braced,
                      absl::StrReplaceAll(braced, {{"{1, 2}", "{1, 2, 3}"}})),
      "");
  EXPECT_EQ(StatementReport(kCc, braced,
                            absl::StrReplaceAll(braced, {{"{1, 2}", "{1}"}})),
            "  removed assertion at dcfs/foo_test.cc:2 in P.U\n"
            "    -   for (int c : {1, 2}) {\n");
  EXPECT_EQ(StatementReport(kCc, braced,
                            absl::StrReplaceAll(braced, {{"{1, 2}", "{}"}})),
            "  removed assertion (2 times) at dcfs/foo_test.cc:2 in P.U\n"
            "    -   for (int c : {1, 2}) {\n");
  EXPECT_EQ(StatementReport(kCc, braced,
                            absl::StrReplaceAll(braced, {{"{1, 2}", "kNone"}})),
            "  changed expected value at dcfs/foo_test.cc:2\n"
            "    -   for (int c : {1, 2}) {\n"
            "    +   for (int c : kNone) {\n"
            "  removed assertion (2 times) at dcfs/foo_test.cc:2 in P.U\n"
            "    -   for (int c : {1, 2}) {\n");
  EXPECT_EQ(StatementReport(
                kCc, braceless,
                absl::StrReplaceAll(braceless, {{"{1, 2}", "{1, 2, 3}"}})),
            "");
  EXPECT_EQ(
      StatementReport(kCc, braceless,
                      absl::StrReplaceAll(braceless, {{"{1, 2}", "{1}"}})),
      "  removed assertion at dcfs/foo_test.cc:2 in P.U\n"
      "    -   for (int c : {1, 2}) Check(c);\n");
  EXPECT_EQ(StatementReport(kCc, braceless,
                            absl::StrReplaceAll(braceless, {{"{1, 2}", "{}"}})),
            "  removed assertion (2 times) at dcfs/foo_test.cc:2 in P.U\n"
            "    -   for (int c : {1, 2}) Check(c);\n");
  EXPECT_EQ(
      StatementReport(kCc, braceless,
                      absl::StrReplaceAll(braceless, {{"{1, 2}", "kNone"}})),
      "  changed expected value at dcfs/foo_test.cc:2\n"
      "    -   for (int c : {1, 2}) Check(c);\n"
      "    +   for (int c : kNone) Check(c);\n"
      "  removed assertion (2 times) at dcfs/foo_test.cc:2 in P.U\n"
      "    -   for (int c : {1, 2}) Check(c);\n");
  std::string counted =
      "TEST(P, U) {\n"
      "  for (int i = 0; i < n; ++i) {\n"
      "    Check(i);\n"
      "  }\n"
      "}\n";
  EXPECT_EQ(StatementReport(kCc, counted,
                            absl::StrReplaceAll(counted, {{"i < n", "i < 0"}})),
            "  changed expected value at dcfs/foo_test.cc:2\n"
            "    -   for (int i = 0; i < n; ++i) {\n"
            "    +   for (int i = 0; i < 0; ++i) {\n");
  std::string py =
      "def test_a(self):\n"
      "    for x in [\"a\", \"b\"]:\n"
      "        self.check(x)\n"
      "    for y in xs:\n"
      "        self.check(y)\n";
  EXPECT_EQ(StatementReport(
                kPy, py, absl::StrReplaceAll(py, {{"\"a\", \"b\"", "\"a\""}})),
            "  removed assertion at tools/foo_test.py:2 in test_a\n"
            "    -     for x in [\"a\", \"b\"]:\n");
  EXPECT_EQ(
      StatementReport(kPy, py, absl::StrReplaceAll(py, {{"in xs", "in ys"}})),
      "  changed expected value at tools/foo_test.py:4\n"
      "    -     for y in xs:\n"
      "    +     for y in ys:\n");
  // A helper's loop that asserts nothing is no finding, and a row gained in
  // a case is free.
  std::string helper =
      "void Fill() {\n"
      "  for (int c : {1, 2}) {\n"
      "    Use(c);\n"
      "  }\n"
      "  for (int c : {1, 2}) Use(c);\n"
      "}\n";
  EXPECT_EQ(StatementReport(kCc, helper,
                            absl::StrReplaceAll(helper, {{"{1, 2}", "{1}"}})),
            "");
  std::string pyhelper =
      "def fill():\n"
      "    for x in [\"a\", \"b\"]:\n"
      "        use(x)\n";
  EXPECT_EQ(StatementReport(
                kPy, pyhelper,
                absl::StrReplaceAll(pyhelper, {{"\"a\", \"b\"", "\"a\""}})),
            "");
}

// A streamed message is no part of the verdict; the call's arguments are.
TEST(WeakensStatements, ARewordedStreamedMessageIsFree) {
  EXPECT_EQ(CaseChange("  EXPECT_THAT(f(), IsEmpty()) << \"old\";",
                       "  EXPECT_THAT(f(),\n              IsEmpty())\n"
                       "      << \"new \" << f();"),
            "");
  EXPECT_EQ(CaseChange("  EXPECT_THAT(f(), IsEmpty()) << \"old\";",
                       "  EXPECT_THAT(f(), SizeIs(1)) << \"new\";"),
            ChangedText("  EXPECT_THAT(f(), IsEmpty()) << \"old\";",
                        "  EXPECT_THAT(f(), SizeIs(1)) << \"new\";"));
  EXPECT_EQ(CaseChange("  EXPECT_TRUE(a << b);", "  EXPECT_TRUE(a << c);"),
            ChangedText("  EXPECT_TRUE(a << b);", "  EXPECT_TRUE(a << c);"));
}

// A deleted file is read as the old side against nothing: the helper it
// holds loses its assertions, and a test case it holds is reported once, as
// the deleted case it is.
TEST(WeakensStatements,
     ADeletedHelperFileIsAFindingAndItsCasesAreReportedOnce) {
  EXPECT_EQ(StatementReport("test/qemu/guest/helper.cc",
                            "void Check() {\n  EXPECT_EQ(y, 5);\n}\n", ""),
            "  removed assertion at test/qemu/guest/helper.cc:2 in Check\n"
            "    -   EXPECT_EQ(y, 5);\n");
  EXPECT_EQ(StatementReport(kCc,
                            "TEST(P, U) {\n  EXPECT_EQ(y, 5);\n"
                            "  EXPECT_EQ(z, 5);\n}\n",
                            ""),
            "  deleted test case: P.U at dcfs/foo_test.cc:1\n"
            "    - TEST(P, U) {\n");
  EXPECT_EQ(StatementReport(kCc,
                            "TEST(P, U) {\n  EXPECT_EQ(y, 5);\n}\n"
                            "void Check() {\n  EXPECT_EQ(z, 5);\n}\n",
                            ""),
            "  deleted test case: P.U at dcfs/foo_test.cc:1\n"
            "    - TEST(P, U) {\n"
            "  removed assertion at dcfs/foo_test.cc:5 in Check\n"
            "    -   EXPECT_EQ(z, 5);\n");
}

// A bare assert is free only as an equality with a literal changed side.
TEST(WeakensStatements, ABareAssertIsFreeOnlyAsAnEqualityOfALiteral) {
  auto change = [](const std::string &from, const std::string &to) {
    return StatementReport(kPy, absl::StrCat("def test_a(self):\n", from, "\n"),
                           absl::StrCat("def test_a(self):\n", to, "\n"));
  };
  auto changed = [](const std::string &from, const std::string &to) {
    return absl::StrCat(
        "  changed expected value at tools/foo_test.py:2\n    - ", from,
        "\n    + ", to, "\n");
  };
  EXPECT_EQ(change("    assert got == 5", "    assert got == 6"), "");
  EXPECT_EQ(change("    assert 'a' == got", "    assert 'b' == got"), "");
  EXPECT_EQ(change("    assert got >= 5", "    assert got >= 6"),
            changed("    assert got >= 5", "    assert got >= 6"));
  EXPECT_EQ(change("    assert got == f(5)", "    assert got == f(6)"),
            changed("    assert got == f(5)", "    assert got == f(6)"));
  EXPECT_EQ(change("    assert got == 5", "    assert other == 5"),
            changed("    assert got == 5", "    assert other == 5"));
  EXPECT_EQ(change("    assert got", "    assert other"),
            changed("    assert got", "    assert other"));
  EXPECT_EQ(
      change("    assert ok and got == 5", "    assert ok and got == 6"),
      changed("    assert ok and got == 5", "    assert ok and got == 6"));
  EXPECT_EQ(change("    assert got == 5, 'a'", "    assert got == 5, 'b'"),
            changed("    assert got == 5, 'a'", "    assert got == 5, 'b'"));
  EXPECT_EQ(change("    assert got != 5", "    assert got != 6"),
            changed("    assert got != 5", "    assert got != 6"));
}

// A test case whose key changes without its identity (a Python class
// renamed) is no deleted case, so its statements are lost one by one.
TEST(WeakensStatements, ARenamedPythonClassLosesItsStatements) {
  std::string before =
      "class FooTest(unittest.TestCase):\n"
      "    def test_x(self):\n"
      "        self.assertEqual(f(), 5)\n";
  EXPECT_EQ(
      StatementReport(kPy, before,
                      absl::StrReplaceAll(before, {{"FooTest", "BarTest"},
                                                   {"assertEqual(f(), 5)",
                                                    "assertGreater(f(), 0)"}})),
      "  removed assertion at tools/foo_test.py:3 in FooTest.test_x\n"
      "    -         self.assertEqual(f(), 5)\n");
}

// A directive ends the text before it: the case after it keeps its own key.
TEST(WeakensStatements, ADirectiveAboveACaseDoesNotChangeItsKey) {
  std::string before =
      "#ifdef __linux__\n"
      "TEST(S, A) {\n  EXPECT_EQ(y, 5);\n}\n"
      "#endif\n"
      "#if X\n"
      "TEST(S, B) {\n  EXPECT_EQ(z, 5);\n}\n"
      "#endif\n";
  EXPECT_EQ(StatementReport(kCc, before,
                            absl::StrReplaceAll(
                                before, {{"EQ(y", "GE(y"}, {"EQ(z", "GE(z"}})),
            "  changed expected value at dcfs/foo_test.cc:3\n"
            "    -   EXPECT_EQ(y, 5);\n"
            "    +   EXPECT_GE(y, 5);\n"
            "  changed expected value at dcfs/foo_test.cc:8\n"
            "    -   EXPECT_EQ(z, 5);\n"
            "    +   EXPECT_GE(z, 5);\n");
  // A statement moved from one case to the other is lost from the first.
  EXPECT_EQ(StatementReport(
                kCc, before,
                absl::StrReplaceAll(
                    before, {{"  EXPECT_EQ(y, 5);\n", ""},
                             {"EXPECT_EQ(z, 5);\n",
                              "EXPECT_EQ(z, 5);\n  EXPECT_EQ(y, 5);\n"}})),
            "  removed assertion at dcfs/foo_test.cc:3 in S.A\n"
            "    -   EXPECT_EQ(y, 5);\n");
}

// A semicolon inside parentheses ends nothing: an `if` with an init
// statement keeps its condition, a `for` header is judged by its table only.
TEST(WeakensStatements, ASemicolonInParenthesesKeepsTheHeader) {
  std::string before =
      "TEST(P, U) {\n"
      "  if (auto s = F(); s.ok()) {\n"
      "    EXPECT_EQ(y, 5);\n"
      "  }\n"
      "  for (int i = 0; i < n; ++i) {\n"
      "    EXPECT_EQ(z, 5);\n"
      "  }\n"
      "}\n";
  EXPECT_EQ(StatementReport(kCc, before,
                            absl::StrReplaceAll(before, {{"i < n", "i < 0"}})),
            "  changed expected value at dcfs/foo_test.cc:5\n"
            "    -   for (int i = 0; i < n; ++i) {\n"
            "    +   for (int i = 0; i < 0; ++i) {\n");
  EXPECT_EQ(StatementReport(kCc, before,
                            absl::StrReplaceAll(before, {{"F()", "G()"}})),
            "  changed expected value at dcfs/foo_test.cc:3\n"
            "    -     EXPECT_EQ(y, 5);\n"
            "    +     EXPECT_EQ(y, 5);\n");
}

// An else block carries the condition it negates, an else-if chain all of
// them, in both languages.
TEST(WeakensStatements, AnElseCarriesItsIfCondition) {
  std::string cc =
      "TEST(P, U) {\n"
      "  if (Mode() == 1) {\n"
      "    Use();\n"
      "  } else if (other) {\n"
      "    Use();\n"
      "  } else {\n"
      "    EXPECT_EQ(y, 5);\n"
      "  }\n"
      "}\n";
  std::string changed =
      "  changed expected value at dcfs/foo_test.cc:7\n"
      "    -     EXPECT_EQ(y, 5);\n"
      "    +     EXPECT_EQ(y, 5);\n";
  EXPECT_EQ(StatementReport(kCc, cc,
                            absl::StrReplaceAll(cc, {{"Mode() == 1", "true"}})),
            changed);
  EXPECT_EQ(StatementReport(kCc, cc,
                            absl::StrReplaceAll(cc, {{"(other)", "(true)"}})),
            changed);
  std::string py =
      "def test_a(self):\n"
      "    if mode == 1:\n"
      "        use()\n"
      "    elif other:\n"
      "        use()\n"
      "    else:\n"
      "        self.assertEqual(f(), 5)\n";
  std::string py_changed =
      "  changed expected value at tools/foo_test.py:7\n"
      "    -         self.assertEqual(f(), 5)\n"
      "    +         self.assertEqual(f(), 5)\n";
  EXPECT_EQ(StatementReport(kPy, py,
                            absl::StrReplaceAll(py, {{"mode == 1", "True"}})),
            py_changed);
  EXPECT_EQ(StatementReport(
                kPy, py, absl::StrReplaceAll(py, {{"elif other", "elif 1"}})),
            py_changed);
}

// Text that is not code is read as removed: the body of an `#if 0` (its
// `#else` is live) and a block comment, whose apostrophe opens no literal.
TEST(WeakensStatements, DeadAndCommentedTextIsNotRead) {
  std::string before =
      "TEST(P, U) {\n"
      "#if 0\n"
      "  EXPECT_EQ(a, 1);\n"
      "#if Y\n"
      "  EXPECT_EQ(b, 1);\n"
      "#endif\n"
      "#endif\n"
      "  /* don't */ EXPECT_EQ(y, 5);\n"
      "#if 0\n"
      "  Dead();\n"
      "#else\n"
      "  EXPECT_EQ(z, 5);\n"
      "#endif\n"
      "}\n";
  EXPECT_EQ(StatementReport(
                kCc, before,
                absl::StrReplaceAll(before, {{"  EXPECT_EQ(a, 1);\n", ""},
                                             {"EXPECT_EQ(b, 1)", "Use()"}})),
            "");
  EXPECT_EQ(StatementReport(kCc, before,
                            absl::StrReplaceAll(before, {{"EQ(y", "GE(y"}})),
            "  changed expected value at dcfs/foo_test.cc:8\n"
            "    -   /* don't */ EXPECT_EQ(y, 5);\n"
            "    +   /* don't */ EXPECT_GE(y, 5);\n");
  EXPECT_EQ(StatementReport(kCc, before,
                            absl::StrReplaceAll(before, {{"EQ(z", "GE(z"}})),
            "  changed expected value at dcfs/foo_test.cc:12\n"
            "    -   EXPECT_EQ(z, 5);\n"
            "    +   EXPECT_GE(z, 5);\n");
}

// TRUE and FALSE of an `ok()` swap freely, as of any other argument.
TEST(WeakensStatements, ATrueOfOkSwapsWithFalseOfOk) {
  EXPECT_EQ(CaseChange("  EXPECT_TRUE(s.ok());", "  EXPECT_FALSE(s.ok());"),
            "");
  EXPECT_EQ(CaseChange("  EXPECT_FALSE(s.ok());", "  EXPECT_THAT(s, IsOk());"),
            "");
}

// A TYPED_TEST_P is a case: its statements and its deletion are read.
TEST(WeakensStatements, ATypedTestPIsACase) {
  std::string before = "TYPED_TEST_P(S, A) {\n  EXPECT_EQ(y, 5);\n}\n";
  EXPECT_EQ(StatementReport(kCc, before,
                            absl::StrReplaceAll(before, {{"EQ(y", "GE(y"}})),
            "  changed expected value at dcfs/foo_test.cc:2\n"
            "    -   EXPECT_EQ(y, 5);\n"
            "    +   EXPECT_GE(y, 5);\n");
  EXPECT_EQ(
      StatementReport(kCc, before + "TEST(P, U) {\n}\n", "TEST(P, U) {\n}\n"),
      "  deleted test case: S.A at dcfs/foo_test.cc:1\n"
      "    - TYPED_TEST_P(S, A) {\n");
}

// Unusual headers, tables and branches the readers meet.
TEST(WeakensStatements, UnusualLoopsAndBranchesReadAsTheyAre) {
  // Brackets before the colon, a scope in the type, nested rows, a table
  // that is more than a table, an else with no block before it.
  std::string cc =
      "TEST(P, U) {\n"
      "  for (auto [a, b] : cases) {\n"
      "    EXPECT_EQ(a, 1);\n"
      "  }\n"
      "  for (std::string c : {f(1, 2), f(3, 4)}) {\n"
      "    EXPECT_EQ(c, 1);\n"
      "  }\n"
      "  if (a) Use();\n"
      "  else {\n"
      "    EXPECT_EQ(y, 5);\n"
      "  }\n"
      "}\n"
      "const char *kRows[] = {\n  \"a\",\n  \"b\",\n};\n";
  EXPECT_EQ(
      StatementReport(kCc, cc,
                      absl::StrReplaceAll(cc, {{"f(3, 4)", "f(3, 4), f(5, 6)"},
                                               {"(y, 5)", "(y, 6)"},
                                               {"  \"b\",\n", ""}})),
      "");
  EXPECT_EQ(StatementReport(
                kCc, cc,
                absl::StrReplaceAll(cc, {{"{f(1, 2), f(3, 4)}", "{f(1, 2)}"}})),
            "  removed assertion at dcfs/foo_test.cc:5 in P.U\n"
            "    -   for (std::string c : {f(1, 2), f(3, 4)}) {\n");
  std::string py =
      "def test_a(self):\n"
      "    for x in [\"a\"] + extra:\n"
      "        self.assertTrue(x)\n"
      "    for y in ys:\n"
      "        use()\n"
      "    else:\n"
      "        assert a == b == c\n"
      "        assert a <= 5\n";
  EXPECT_EQ(
      StatementReport(kPy, py,
                      absl::StrReplaceAll(py, {{"[\"a\"]", "[\"b\"]"}})),
      "");  // Two comparisons, or one that is no equality, are never free.
  EXPECT_EQ(
      StatementReport(kPy, py, absl::StrReplaceAll(py, {{"== c", "== d"}})),
      "  changed expected value at tools/foo_test.py:7\n"
      "    -         assert a == b == c\n"
      "    +         assert a == b == d\n");
  EXPECT_EQ(
      StatementReport(kPy, py, absl::StrReplaceAll(py, {{"<= 5", "<= 6"}})),
      "  changed expected value at tools/foo_test.py:8\n"
      "    -         assert a <= 5\n"
      "    +         assert a <= 6\n");
}

// A directive's dead branch may end with an `#elif` or never end, a block
// comment may never close, and a deleted file may end with no newline.
TEST(WeakensStatements, DeadBranchesAndCommentsMayBeUnterminated) {
  std::string before =
      "TEST(P, U) {\n"
      "#if 0\n"
      "  EXPECT_EQ(a, 1);\n"
      "#elif Y\n"
      "  EXPECT_EQ(z, 5);\n"
      "#endif\n"
      "}\n"
      "TEST(P, V) {\n"
      "  EXPECT_EQ(y, 5);\n"
      "}\n";
  EXPECT_EQ(StatementReport(kCc, before,
                            absl::StrReplaceAll(before, {{"EQ(z", "GE(z"}})),
            "  changed expected value at dcfs/foo_test.cc:5\n"
            "    -   EXPECT_EQ(z, 5);\n"
            "    +   EXPECT_GE(z, 5);\n");
  EXPECT_EQ(StatementReport(kCc, before + "#if 0\nTEST(P, W) {\n",
                            before + "#if 0\nTEST(P, W) { EXPECT_EQ(q, 1);\n"),
            "");
  EXPECT_EQ(
      StatementReport(
          kCc, before + "/* open\n",
          absl::StrReplaceAll(before, {{"(a, 1)", "(a, 2)"}}) + "/* open\n"),
      "");
  EXPECT_EQ(StatementReport("test/qemu/guest/helper.cc",
                            "void Check() {\n  EXPECT_EQ(y, 5);\n}", ""),
            "  removed assertion at test/qemu/guest/helper.cc:2 in Check\n"
            "    -   EXPECT_EQ(y, 5);\n");
}

// A table row that names an assertion inside a literal is no statement: the
// line pairing judges the row, as it does any quoted line.
TEST(WeakensStatements, ARowThatNamesAnAssertionInALiteralIsJudgedByLine) {
  std::string rows =
      "const char *kRows[][2] = {\n"
      "    {\"EXPECT_EQ(a, 1);\", \"EXPECT_GE(a, 1);\"},\n"
      "    \"  EXPECT_EQ(y, 5);\",\n"
      "};\n";
  EXPECT_EQ(
      StatementReport(
          kCc, rows,
          absl::StrReplaceAll(rows, {{"EXPECT_EQ(a, 1)", "EXPECT_EQ(a, 2)"},
                                     {"EXPECT_EQ(y, 5)", "EXPECT_EQ(y, 6)"}})),
      "  changed expected value at dcfs/foo_test.cc:2\n"
      "    -     {\"EXPECT_EQ(a, 1);\", \"EXPECT_GE(a, 1);\"},\n"
      "    +     {\"EXPECT_EQ(a, 2);\", \"EXPECT_GE(a, 1);\"},\n"
      "  changed expected value at dcfs/foo_test.cc:3\n"
      "    -     \"  EXPECT_EQ(y, 5);\",\n"
      "    +     \"  EXPECT_EQ(y, 6);\",\n");
}

// A macro whose body wraps an assertion is a function of its own, named
// after the macro: what its body asserts is judged like a helper's.
TEST(WeakensStatements, AMacroBodyThatWrapsAnAssertionIsJudged) {
  std::string one =
      "#define CHECK_X(v) EXPECT_EQ(v, 1)\n"
      "TEST(P, U) {\n  CHECK_X(a);\n}\n";
  EXPECT_EQ(
      StatementReport(kCc, one, absl::StrReplaceAll(one, {{"EQ(v", "GE(v"}})),
      "  changed expected value at dcfs/foo_test.cc:1\n"
      "    - #define CHECK_X(v) EXPECT_EQ(v, 1)\n"
      "    + #define CHECK_X(v) EXPECT_GE(v, 1)\n");
  EXPECT_EQ(StatementReport(
                kCc, one,
                absl::StrReplaceAll(one, {{"EXPECT_EQ(v, 1)", "(void)(v)"}})),
            "  removed assertion at dcfs/foo_test.cc:1 in #define CHECK_X\n"
            "    - #define CHECK_X(v) EXPECT_EQ(v, 1)\n");
  // A literal changed in the body is as free as in a function.
  EXPECT_EQ(
      StatementReport(kCc, one, absl::StrReplaceAll(one, {{"v, 1", "v, 2"}})),
      "");
  std::string several =
      "#define EXPECT_ROUNDTRIP(x) \\\n"
      "  do { \\\n"
      "    EXPECT_EQ(Decode(Encode(x)), x); \\\n"
      "    EXPECT_TRUE(Valid(x)); \\\n"
      "  } while (0)\n"
      "TEST(P, U) {\n  EXPECT_ROUNDTRIP(a);\n}\n";
  EXPECT_EQ(StatementReport(
                kCc, several,
                absl::StrReplaceAll(
                    several, {{"EXPECT_TRUE(Valid(x))", "EXPECT_TRUE(true)"}})),
            "  changed expected value at dcfs/foo_test.cc:4\n"
            "    -     EXPECT_TRUE(Valid(x)); \\\n"
            "    +     EXPECT_TRUE(true); \\\n");
  // The statements after the macro are the next function's: a macro without
  // a semicolon ends where its definition does.
  EXPECT_EQ(StatementReport(kCc, one + "EXPECT_EQ(b, 1);\n",
                            absl::StrReplaceAll(one + "EXPECT_EQ(b, 1);\n",
                                                {{"EQ(b", "GE(b"}})),
            "  changed expected value at dcfs/foo_test.cc:5\n"
            "    - EXPECT_EQ(b, 1);\n"
            "    + EXPECT_GE(b, 1);\n");
  // A macro whose body calls a macro is judged whole: what it wraps is not
  // read, so any change of the body is a finding, a layout change none.
  std::string helper =
      "#define CHECK_Y(v) CHECK_X(v)\n"
      "TEST(P, U) {\n  CHECK_Y(a);\n}\n";
  EXPECT_EQ(StatementReport(
                kCc, helper,
                absl::StrReplaceAll(helper, {{"CHECK_X(v)", "(void)(v)"}})),
            "  removed assertion at dcfs/foo_test.cc:1 in #define CHECK_Y\n"
            "    - #define CHECK_Y(v) CHECK_X(v)\n");
  EXPECT_EQ(StatementReport(
                kCc, helper,
                absl::StrReplaceAll(helper, {{"CHECK_X(v)", "CHECK_Z(v)"}})),
            "  changed expected value at dcfs/foo_test.cc:1\n"
            "    - #define CHECK_Y(v) CHECK_X(v)\n"
            "    + #define CHECK_Y(v) CHECK_Z(v)\n");
  EXPECT_EQ(StatementReport(
                kCc, helper,
                absl::StrReplaceAll(helper, {{"CHECK_X(v)", "CHECK_X( v )"}})),
            "");
  // A macro whose body calls anything is judged whole, a lowercase call
  // too.
  std::string low =
      "#define LOW(v) use(v)\n"
      "TEST(P, U) {\n  LOW(a);\n}\n";
  EXPECT_EQ(StatementReport(
                kCc, low, absl::StrReplaceAll(low, {{"use(v)", "(void)(v)"}})),
            "  removed assertion at dcfs/foo_test.cc:1 in #define LOW\n"
            "    - #define LOW(v) use(v)\n");
  // A name that is a parameter of the macro, followed by a parenthesis, is
  // a declarator or a call of an argument, no call of something else; a
  // body that calls one and something else is still judged whole.
  std::string declare =
      "#define DECLARE(name, ...) absl::Status name(__VA_ARGS__)\n"
      "TEST(P, U) {\n  EXPECT_EQ(a, 1);\n}\n";
  EXPECT_EQ(StatementReport(
                kCc, declare,
                absl::StrReplaceAll(declare, {{"absl::Status", "Status"}})),
            "");
  EXPECT_EQ(
      StatementReport(kCc, declare,
                      absl::StrReplaceAll(
                          declare, {{"#define DECLARE(name, ...) absl::Status "
                                     "name(__VA_ARGS__)\n",
                                     ""}})),
      "");
  std::string run =
      "#define RUN(f, v) f(Check(v))\n"
      "TEST(P, U) {\n  RUN(g, a);\n}\n";
  EXPECT_EQ(StatementReport(
                kCc, run, absl::StrReplaceAll(run, {{"f(Check(v))", "f(v)"}})),
            "  removed assertion at dcfs/foo_test.cc:1 in #define RUN\n"
            "    - #define RUN(f, v) f(Check(v))\n");
  // A body that calls nothing is not judged: a constant redefined is no
  // assertion, and nothing in this check judges it.
  std::string plain =
      "#define EXPR(v) (v)\n#define kLimit 5\n"
      "TEST(P, U) {\n  EXPECT_LT(a, kLimit);\n}\n";
  EXPECT_EQ(
      StatementReport(kCc, plain,
                      absl::StrReplaceAll(
                          plain, {{"(v)\n", "0\n"}, {"kLimit 5", "kLimit 6"}})),
      "");
}

// What a condition of the preprocessor guards is part of a statement's text,
// whether it is the `#if 0` the reader once left out or any other: a case put
// into one has all its statements changed.
TEST(WeakensStatements, AConditionOfThePreprocessorGuardsTheStatementsInIt) {
  std::string plain = "TEST(P, U) {\n  EXPECT_EQ(y, 5);\n}\n";
  for (std::string_view condition :
       {"#ifdef NEVER_DEFINED", "#if false", "#if (0)", "#if 0 && X",
        "#ifndef __linux__", "#if !defined(__linux__)"}) {
    EXPECT_EQ(StatementReport(kCc, plain,
                              absl::StrCat(condition, "\n", plain, "#endif\n")),
              "  changed expected value at dcfs/foo_test.cc:2\n"
              "    -   EXPECT_EQ(y, 5);\n"
              "    +   EXPECT_EQ(y, 5);\n")
        << condition;
  }
  // The same condition on both sides is free, whatever its layout.
  EXPECT_EQ(StatementReport(kCc, "#if  X&&Y\n" + plain + "#endif\n",
                            "#if X && Y\n" + plain + "#endif\n"),
            "");
  // The same goes for a statement inside a function, and one that moves
  // from a branch to the other loses the condition it was under.
  std::string inside =
      "TEST(P, U) {\n"
      "#ifdef A\n"
      "  EXPECT_EQ(y, 5);\n"
      "#else\n"
      "  EXPECT_EQ(z, 5);\n"
      "#endif\n"
      "}\n";
  EXPECT_EQ(
      StatementReport(kCc, inside,
                      absl::StrReplaceAll(inside, {{"ifdef A", "ifdef B"}})),
      "  changed expected value at dcfs/foo_test.cc:3\n"
      "    -   EXPECT_EQ(y, 5);\n"
      "    +   EXPECT_EQ(y, 5);\n"
      "  changed expected value at dcfs/foo_test.cc:5\n"
      "    -   EXPECT_EQ(z, 5);\n"
      "    +   EXPECT_EQ(z, 5);\n");
  std::string swapped =
      "TEST(P, U) {\n"
      "#ifdef A\n"
      "  EXPECT_EQ(z, 5);\n"
      "#else\n"
      "  EXPECT_EQ(y, 5);\n"
      "#endif\n"
      "}\n";
  EXPECT_EQ(StatementReport(kCc, inside, swapped),
            "  changed expected value at dcfs/foo_test.cc:3\n"
            "    -   EXPECT_EQ(y, 5);\n"
            "    +   EXPECT_EQ(z, 5);\n"
            "  changed expected value at dcfs/foo_test.cc:5\n"
            "    -   EXPECT_EQ(z, 5);\n"
            "    +   EXPECT_EQ(y, 5);\n");
  // A statement in both an `#if` and an `if` has both guards, in the order
  // they open: moving the `if` out of the `#if` changes it.
  std::string both =
      "TEST(P, U) {\n"
      "#ifdef A\n"
      "  if (b) {\n"
      "    EXPECT_EQ(y, 5);\n"
      "  }\n"
      "#endif\n"
      "}\n";
  EXPECT_EQ(StatementReport(kCc, both,
                            absl::StrReplaceAll(
                                both, {{"#ifdef A\n", ""}, {"#endif\n", ""}})),
            "  changed expected value at dcfs/foo_test.cc:4\n"
            "    -     EXPECT_EQ(y, 5);\n"
            "    +     EXPECT_EQ(y, 5);\n");
}

// A loop put around an assertion is a guard: it may never run. A loop that
// is on both sides stays out of the statement's text, whatever its header
// says, and its inline table is judged by its rows.
TEST(WeakensStatements, ALoopNewlyAroundAnAssertionIsAFinding) {
  std::string plain = "TEST(P, U) {\n  EXPECT_EQ(y, 5);\n}\n";
  std::string moved =
      "  changed expected value at dcfs/foo_test.cc:2\n"
      "    -   EXPECT_EQ(y, 5);\n"
      "    +     EXPECT_EQ(y, 5);\n";
  for (std::string_view header :
       {"for (int i = 0; i < 0; ++i)", "for (int c : std::vector<int>{})",
        "for (int c : {})", "while (false)"}) {
    EXPECT_EQ(
        StatementReport(kCc, plain,
                        absl::StrCat("TEST(P, U) {\n  ", header,
                                     " {\n    EXPECT_EQ(y, 5);\n  }\n}\n")),
        moved)
        << header;
  }
  EXPECT_EQ(
      StatementReport(kCc, plain,
                      "TEST(P, U) {\n  do {\n    EXPECT_EQ(y, 5);\n  } while "
                      "(false);\n}\n"),
      moved);
  // A braceless loop is a loop, and its text holds no row of its own.
  EXPECT_EQ(StatementReport(kCc, plain,
                            "TEST(P, U) {\n  for (int i = 0; i < 0; ++i)\n"
                            "    EXPECT_EQ(y, 5);\n}\n"),
            "  changed expected value at dcfs/foo_test.cc:2\n"
            "    -   EXPECT_EQ(y, 5);\n"
            "    +     EXPECT_EQ(y, 5);\n");
  // A loop around one of two assertions leaves the other as it was.
  EXPECT_EQ(
      StatementReport(
          kCc, "TEST(P, U) {\n  EXPECT_EQ(y, 5);\n  EXPECT_EQ(z, 5);\n}\n",
          "TEST(P, U) {\n  EXPECT_EQ(y, 5);\n  for (int c : {})\n"
          "    EXPECT_EQ(z, 5);\n}\n"),
      "  changed expected value at dcfs/foo_test.cc:3\n"
      "    -   EXPECT_EQ(z, 5);\n"
      "    +     EXPECT_EQ(z, 5);\n");
  std::string py = "def test_a(self):\n    self.assertTrue(x)\n";
  for (std::string_view header : {"for _ in range(0):", "for _ in []:"}) {
    EXPECT_EQ(StatementReport(kPy, py,
                              absl::StrCat("def test_a(self):\n    ", header,
                                           "\n        self.assertTrue(x)\n")),
              "  changed expected value at tools/foo_test.py:2\n"
              "    -     self.assertTrue(x)\n"
              "    +         self.assertTrue(x)\n")
        << header;
  }
}

// A loop that was there stays out of the text: a braceless one as a braced
// one, in either language, and a row of its table is judged either way.
TEST(WeakensStatements, ALoopOnBothSidesIsNoGuardAndItsRowsAreJudged) {
  std::string braceless =
      "TEST(P, U) {\n"
      "  for (int c : {1, 2})\n"
      "    EXPECT_GT(f(c), 0);\n"
      "  for (int i = 0; i < n; ++i) EXPECT_EQ(z, 5);\n"
      "}\n";
  EXPECT_EQ(
      StatementReport(kCc, braceless,
                      absl::StrReplaceAll(braceless, {{"{1, 2}", "{1, 2, 3}"},
                                                      {"i < n", "i < n + 1"}})),
      "  changed expected value at dcfs/foo_test.cc:4\n"
      "    -   for (int i = 0; i < n; ++i) EXPECT_EQ(z, 5);\n"
      "    +   for (int i = 0; i < n + 1; ++i) EXPECT_EQ(z, 5);\n");
  EXPECT_EQ(StatementReport(
                kCc, braceless,
                absl::StrReplaceAll(braceless, {{"{1, 2}", "{1, 2, 3}"}})),
            "");
  EXPECT_EQ(
      StatementReport(kCc, braceless,
                      absl::StrReplaceAll(braceless, {{"{1, 2}", "{1}"}})),
      "  removed assertion at dcfs/foo_test.cc:2 in P.U\n"
      "    -   for (int c : {1, 2})\n"
      "          EXPECT_GT(f(c), 0);\n");
  // A loop around a loop is still two loops, and one inside a branch.
  std::string nested =
      "TEST(P, U) {\n"
      "  if (a) for (int c : {1, 2}) for (int d : {3}) EXPECT_GT(c, d);\n"
      "}\n";
  EXPECT_EQ(StatementReport(kCc, nested,
                            absl::StrReplaceAll(nested, {{"{3}", "{3, 4}"}})),
            "");
  EXPECT_EQ(StatementReport(kCc, nested,
                            absl::StrReplaceAll(nested, {{"{3}", "{}"}})),
            "  removed assertion at dcfs/foo_test.cc:2 in P.U\n"
            "    -   if (a) for (int c : {1, 2}) for (int d : {3}) "
            "EXPECT_GT(c, d);\n");
  EXPECT_EQ(StatementReport(
                kCc, nested,
                absl::StrReplaceAll(nested, {{"for (int c : {1, 2}) ", ""}})),
            "  removed assertion (3 times) at dcfs/foo_test.cc:2 in P.U\n"
            "    -   if (a) for (int c : {1, 2}) for (int d : {3}) "
            "EXPECT_GT(c, d);\n"
            "  changed expected value at dcfs/foo_test.cc:2\n"
            "    -   if (a) for (int c : {1, 2}) for (int d : {3}) "
            "EXPECT_GT(c, d);\n"
            "    +   if (a) for (int d : {3}) EXPECT_GT(c, d);\n");
}

// The report of a commit that changes two files, dcfs/a_test.cc and
// dcfs/b_test.cc (`a` and `b` are their contents before and after), when the
// BUILD file of the package at the tip reads `build` (empty: none).
struct TwoFiles {
  TwoFiles(std::string a_before_text, std::string a_after_text,
           std::string b_before_text, std::string b_after_text)
      : a_before(std::move(a_before_text)),
        a_after(std::move(a_after_text)),
        b_before(std::move(b_before_text)),
        b_after(std::move(b_after_text)) {}

  std::string a_before;
  std::string a_after;
  std::string b_before;
  std::string b_after;
};

struct NamedFile {
  NamedFile(std::string_view file_path, std::string before_text,
            std::string after_text)
      : path(file_path),
        before(std::move(before_text)),
        after(std::move(after_text)) {}

  std::string_view path;
  std::string before;
  std::string after;
};

ScriptedRunner FilesRunner(const std::vector<NamedFile> &files,
                           const std::string &build, std::string_view package) {
  std::string diff;
  for (const NamedFile &file : files) {
    absl::StrAppend(&diff, UnifiedDiff(file.path, file.before, file.after));
  }
  ScriptedRunner runner = TwoCommits(diff, "1.1: move\n");
  for (const NamedFile &file : files) {
    runner.answers[ShowFile(true, file.path)] =
        file.before.empty() ? NoSuchPath(true, file.path)
                            : Exit(0, file.before);
    runner.answers[ShowFile(false, file.path)] =
        file.after.empty() ? NoSuchPath(false, file.path) : Exit(0, file.after);
  }
  for (std::string_view candidate :
       {"dcfs/BUILD.bazel", "BUILD.bazel", "tools/BUILD.bazel"}) {
    runner.answers[absl::StrCat("git show ", kLast, ":", candidate)] =
        build.empty() || candidate != package
            ? Exit(kFatal, absl::StrCat("fatal: path '", candidate,
                                        "' does not exist in '", kLast, "'\n"))
            : Exit(0, build);
  }
  return runner;
}

ScriptedRunner TwoFileRunner(const TwoFiles &files, const std::string &build,
                             std::string_view package, std::string_view a,
                             std::string_view b) {
  return FilesRunner(
      {{a, files.a_before, files.a_after}, {b, files.b_before, files.b_after}},
      build, package);
}

std::string TwoFileReport(const TwoFiles &files, const std::string &build,
                          std::string_view package = "dcfs/BUILD.bazel",
                          std::string_view a = "dcfs/a_test.cc",
                          std::string_view b = "dcfs/b_test.cc") {
  ScriptedRunner runner = TwoFileRunner(files, build, package, a, b);
  absl::StatusOr<WeakensReport> report = CheckWeakens(runner, MakeOptions());
  EXPECT_TRUE(report.ok()) << report.status();
  if (!report.ok() || report->commits.empty()) return "";
  return ReportText(report->commits[0].findings);
}

constexpr char kBuilt[] =
    "cc_test(\n    name = \"b_test\",\n    srcs = [\"b_test.cc\"],\n)\n";

// A case that moves to a file a test builds is judged against its copy there.
TEST(WeakensStatements, ACaseMovedToABuiltFileIsJudgedAgainstItsCopy) {
  std::string two = "TEST(P, U) {\n  EXPECT_EQ(y, 5);\n  EXPECT_EQ(z, 5);\n}\n";
  std::string keep = "TEST(P, V) {\n  EXPECT_EQ(x, 1);\n}\n";
  EXPECT_EQ(TwoFileReport({keep + two, keep, "", two}, kBuilt), "");
  EXPECT_EQ(TwoFileReport({keep + two, keep, "",
                           absl::StrReplaceAll(two, {{"EQ(y", "GE(y"}})},
                          kBuilt),
            "  changed expected value at dcfs/a_test.cc:5\n"
            "    -   EXPECT_EQ(y, 5);\n"
            "    +   EXPECT_GE(y, 5);\n");
  EXPECT_EQ(TwoFileReport(
                {keep + two, keep, "", "TEST(P, U) {\n  EXPECT_EQ(y, 5);\n}\n"},
                kBuilt),
            "  removed assertion at dcfs/a_test.cc:6 in P.U\n"
            "    -   EXPECT_EQ(z, 5);\n");
  // The copy may be written with a free equivalence, in a helper as well.
  EXPECT_EQ(
      TwoFileReport({"void Check() {\n  ASSERT_EQ(y, 5);\n}\n" + keep, keep, "",
                     "void Check() {\n  EXPECT_THAT(y, Eq(5));\n}\n"},
                    kBuilt),
      "");
}

// The same case moved to a file no test rule names is as lost as it was.
TEST(WeakensStatements, ACaseMovedToAFileNoTestBuildsIsLost) {
  std::string two = "TEST(P, U) {\n  EXPECT_EQ(y, 5);\n  EXPECT_EQ(z, 5);\n}\n";
  std::string keep = "TEST(P, V) {\n  EXPECT_EQ(x, 1);\n}\n";
  std::string lost =
      "  removed assertion at dcfs/a_test.cc:5 in P.U\n"
      "    -   EXPECT_EQ(y, 5);\n"
      "  removed assertion at dcfs/a_test.cc:6 in P.U\n"
      "    -   EXPECT_EQ(z, 5);\n";
  EXPECT_EQ(TwoFileReport({keep + two, keep, "", two}, ""), lost);
  EXPECT_EQ(TwoFileReport({keep + two, keep, "", two},
                          "cc_library(\n    name = \"b_test\",\n"
                          "    srcs = [\"b_test.cc\"],\n)\n"),
            lost);
  EXPECT_EQ(TwoFileReport({keep + two, keep, "", two},
                          "cc_test(\n    name = \"t\",\n"
                          "    srcs = [\"a_test.cc\"],\n"
                          "    data = [\"b_test.cc\"],\n)\n"),
            lost);
  // A file that had the function already received no move of it.
  std::string check = "void Check() {\n  EXPECT_EQ(y, 5);\n}\n";
  EXPECT_EQ(TwoFileReport({keep + check, keep, check, check + keep}, kBuilt),
            "  removed assertion at dcfs/a_test.cc:5 in Check\n"
            "    -   EXPECT_EQ(y, 5);\n");
}

// A package's BUILD file names its sources as labels or from a parent
// directory, and a macro whose name ends _test is a test rule.
TEST(WeakensStatements, TheSourcesOfATestRuleAreReadFromItsPackage) {
  std::string two = "TEST(P, U) {\n  EXPECT_EQ(y, 5);\n}\n";
  std::string keep = "TEST(P, V) {\n  EXPECT_EQ(x, 1);\n}\n";
  for (std::string_view srcs :
       {R"([":b_test.cc"])", R"(["//dcfs:b_test.cc"])",
        R"(["x.cc"] + ["b_test.cc"])", R"(select({"//a": ["b_test.cc"]}))"}) {
    EXPECT_EQ(TwoFileReport(
                  {keep + two, keep, "", two},
                  absl::StrCat("dcfs_test(name = \"t\", srcs = ", srcs, ")\n")),
              "")
        << srcs;
  }
  EXPECT_EQ(
      TwoFileReport({keep + two, keep, "", two},
                    "load(\"x\", \"y\")\ncc_test(\n    name = \"t\",\n"
                    "    srcs = [\"a_test.cc\"],\n    size = \"small\",\n)\n"
                    "cc_test(\n    name = \"u\",\n"
                    "    srcs = [\"b_test.cc\"],\n)\n"),
      "");
  EXPECT_EQ(TwoFileReport({keep + two, keep, "", two},
                          "cc_test(\n    name = \"t\",\n"
                          "    srcs = [\"a_test.cc\"],\n)\n"),
            "  removed assertion at dcfs/a_test.cc:5 in P.U\n"
            "    -   EXPECT_EQ(y, 5);\n");
  // A package at the root of the tree names its sources by their path.
  EXPECT_EQ(
      TwoFileReport({keep + two, keep, "", two},
                    "cc_test(name = \"t\", srcs = [\"dcfs/b_test.cc\"])\n",
                    "BUILD.bazel"),
      "");
  EXPECT_EQ(TwoFileReport({keep + two, keep, "", two},
                          "cc_test(name = \"t\", srcs = [\"b_test.cc\"])\n",
                          "BUILD.bazel"),
            "  removed assertion at dcfs/a_test.cc:5 in P.U\n"
            "    -   EXPECT_EQ(y, 5);\n");
}

// A whole test file that is moved or renamed to a built file loses nothing,
// in either language; one renamed to a file no rule names loses it all.
TEST(WeakensStatements, ARenamedTestFileIsJudgedAgainstItsCopy) {
  std::string cc = "TEST(P, U) {\n  EXPECT_EQ(y, 5);\n}\n";
  EXPECT_EQ(TwoFileReport({cc, "", "", cc}, kBuilt), "");
  EXPECT_EQ(TwoFileReport({cc, "", "", cc},
                          "cc_test(name = \"t\", srcs = [\"c_test.cc\"])\n"),
            "  removed assertion at dcfs/a_test.cc:2 in P.U\n"
            "    -   EXPECT_EQ(y, 5);\n");
  std::string py =
      "class T(unittest.TestCase):\n"
      "    def test_a(self):\n"
      "        self.assertEqual(f(), 5)\n";
  std::string built = "py_test(name = \"t\", srcs = [\"b_test.py\"])\n";
  EXPECT_EQ(TwoFileReport({py, "", "", py}, built, "tools/BUILD.bazel",
                          "tools/a_test.py", "tools/b_test.py"),
            "");
  EXPECT_EQ(
      TwoFileReport({py, "", "",
                     absl::StrReplaceAll(py, {{"5", "6"}, {"Equal", "True"}})},
                    built, "tools/BUILD.bazel", "tools/a_test.py",
                    "tools/b_test.py"),
      "  changed expected value at tools/a_test.py:3\n"
      "    -         self.assertEqual(f(), 5)\n"
      "    +         self.assertTrue(f(), 6)\n");
}

// A BUILD file that cannot be read is no verdict.
TEST(WeakensStatements, AnUnreadableBuildFileIsAnError) {
  std::string two = "TEST(P, U) {\n  EXPECT_EQ(y, 5);\n}\n";
  ScriptedRunner runner =
      TwoFileRunner({two, "", "", two}, "", "dcfs/BUILD.bazel",
                    "dcfs/a_test.cc", "dcfs/b_test.cc");
  runner.answers.erase(absl::StrCat("git show ", kLast, ":dcfs/BUILD.bazel"));
  EXPECT_THAT(CheckWeakens(runner, MakeOptions()), Not(::absl_testing::IsOk()));
}

// A function the built file already had, or one that stays in the old file,
// is no move: the old file's statements are judged against its own.
TEST(WeakensStatements, OnlyAFunctionThatLeavesAFileIsJudgedAgainstItsCopy) {
  std::string two = "TEST(P, U) {\n  EXPECT_EQ(y, 5);\n  EXPECT_EQ(z, 5);\n}\n";
  std::string one = "TEST(P, U) {\n  EXPECT_EQ(y, 5);\n}\n";
  std::string other = "TEST(P, W) {\n  EXPECT_EQ(x, 1);\n}\n";
  EXPECT_EQ(TwoFileReport({two, "", other, other + two}, kBuilt), "");
  EXPECT_EQ(
      TwoFileReport({two, one, "", "TEST(P, U) {\n  EXPECT_EQ(z, 5);\n}\n"},
                    kBuilt),
      "  removed assertion at dcfs/a_test.cc:3 in P.U\n"
      "    -   EXPECT_EQ(z, 5);\n");
}

// A function that two files have and one of them loses to a third is judged
// in the file that keeps it against its own statements.
TEST(WeakensStatements, AFunctionThatStaysInAFileIsNoMoveOfThatFile) {
  std::string two =
      "void Check() {\n  EXPECT_EQ(y, 5);\n  EXPECT_EQ(z, 5);\n}\n";
  std::string one = "void Check() {\n  EXPECT_EQ(y, 5);\n}\n";
  ScriptedRunner runner = FilesRunner({{"dcfs/a_test.cc", two, one},
                                       {"dcfs/c_test.cc", two, ""},
                                       {"dcfs/b_test.cc", "", two}},
                                      kBuilt, "dcfs/BUILD.bazel");
  absl::StatusOr<WeakensReport> report = CheckWeakens(runner, MakeOptions());
  ASSERT_TRUE(report.ok()) << report.status();
  ASSERT_EQ(report->commits.size(), 1);
  EXPECT_EQ(ReportText(report->commits[0].findings),
            "  removed assertion at dcfs/a_test.cc:3 in Check\n"
            "    -   EXPECT_EQ(z, 5);\n");
}

// BUILD files with other spellings: quotes, names that are no calls.
TEST(WeakensStatements, ABuildFileMayQuoteAndAssignAsItLikes) {
  std::string two = "TEST(P, U) {\n  EXPECT_EQ(y, 5);\n}\n";
  EXPECT_EQ(TwoFileReport({two, "", "", two},
                          "x_test = 1\nload('a', 'b_test')\n"
                          "cc_test(name = 't', srcs = ['b_test.cc'])\ncc_test"),
            "");
}

// What the macro and `#if` readers meet at their edges.
TEST(WeakensStatements, TheDirectiveReaderMeetsItsEdges) {
  std::string before =
      "#endif\n"
      "#define\n"
      "#define EMPTY\n"
      "#define ALL EXPECT_EQ(a, 1)\n"
      "#define STR(v) do { Use(#v); EXPECT_STREQ(#v, \"x\"); } while (0)\n"
      "#if X\n"
      "#include <a>\n"
      "#endif\n"
      "TEST(P, U) {\n"
      "  {\n"
      "    EXPECT_EQ(y, 5);\n"
      "  }\n"
      "  if (Any([] { for (int c : {1}) Use(c); return true; })) {\n"
      "    EXPECT_EQ(z, 5);\n"
      "  }\n"
      "}\n";
  EXPECT_EQ(StatementReport(kCc, before,
                            absl::StrReplaceAll(before, {{"(a, 1)", "(a, 2)"},
                                                         {"\"x\"", "\"y\""}})),
            "");
  EXPECT_EQ(StatementReport(
                kCc, before,
                absl::StrReplaceAll(before, {{"ALL EXPECT_EQ", "ALL EXPECT_GE"},
                                             {"EQ(y", "GE(y"}})),
            "  changed expected value at dcfs/foo_test.cc:4\n"
            "    - #define ALL EXPECT_EQ(a, 1)\n"
            "    + #define ALL EXPECT_GE(a, 1)\n"
            "  changed expected value at dcfs/foo_test.cc:11\n"
            "    -     EXPECT_EQ(y, 5);\n"
            "    +     EXPECT_GE(y, 5);\n");
  EXPECT_EQ(
      StatementReport(
          kPy,
          "def test_a(self):\n    else:\n        self.assertEqual(f(), 5)\n",
          "def test_a(self):\n    else:\n        self.assertEqual(f(), 6)\n"),
      "");
}

// A loop's header is judged on its own, once, with the elements of an
// inline list left out: a changed header is a finding, a re-laid-out one is
// not, and a row gained is free.
TEST(WeakensStatements, AChangedLoopHeaderIsOneFindingWhateverItHolds) {
  std::string cc =
      "TEST(P, U) {\n"
      "  for (int c : {1, 2}) {\n"
      "    EXPECT_GT(f(c), 0);\n"
      "    EXPECT_GT(g(c), 0);\n"
      "  }\n"
      "}\n";
  EXPECT_EQ(StatementReport(kCc, cc,
                            absl::StrReplaceAll(cc, {{"for (int c : {1, 2}) {",
                                                      "for (int c :\n"
                                                      "       {1, 2, 3}) {"}})),
            "");
  EXPECT_EQ(
      StatementReport(kCc, cc, absl::StrReplaceAll(cc, {{"int c", "long c"}})),
      "  changed expected value at dcfs/foo_test.cc:2\n"
      "    -   for (int c : {1, 2}) {\n"
      "    +   for (long c : {1, 2}) {\n");
  EXPECT_EQ(
      StatementReport(kCc, cc, absl::StrReplaceAll(cc, {{"{1, 2}", "kNone"}})),
      "  changed expected value at dcfs/foo_test.cc:2\n"
      "    -   for (int c : {1, 2}) {\n"
      "    +   for (int c : kNone) {\n"
      "  removed assertion (2 times) at dcfs/foo_test.cc:2 in P.U\n"
      "    -   for (int c : {1, 2}) {\n");
  std::string py =
      "def test_a(self):\n"
      "    for x in xs:\n"
      "        self.assertTrue(x)\n"
      "    for y in [\"a\"] + extra:\n"
      "        self.assertTrue(y)\n";
  EXPECT_EQ(
      StatementReport(kPy, py, absl::StrReplaceAll(py, {{"in xs", "in ys"}})),
      "  changed expected value at tools/foo_test.py:2\n"
      "    -     for x in xs:\n"
      "    +     for x in ys:\n");
  EXPECT_EQ(StatementReport(kPy, py,
                            absl::StrReplaceAll(py, {{"[\"a\"]", "[\"b\"]"}})),
            "");
}

// Rows and statements removed with a whole loop are one finding per distinct
// text, with how often.
TEST(WeakensStatements, RemovedStatementsOfOneTextAreOneFindingWithACount) {
  std::string cc =
      "TEST(P, U) {\n"
      "  for (int c : {1, 2, 3}) {\n"
      "    EXPECT_GT(f(c), 0);\n"
      "  }\n"
      "  EXPECT_EQ(y, 5);\n"
      "  EXPECT_EQ(y, 5);\n"
      "}\n";
  EXPECT_EQ(StatementReport(kCc, cc, "TEST(P, U) {\n}\n"),
            "  removed assertion (4 times) at dcfs/foo_test.cc:2 in P.U\n"
            "    -   for (int c : {1, 2, 3}) {\n"
            "  removed assertion at dcfs/foo_test.cc:3 in P.U\n"
            "    -     EXPECT_GT(f(c), 0);\n"
            "  removed assertion (2 times) at dcfs/foo_test.cc:5 in P.U\n"
            "    -   EXPECT_EQ(y, 5);\n");
}

// A list that is a subscript is no inline list: its text is part of the
// header; a call of any name makes a macro body judged whole.
TEST(WeakensStatements, ASubscriptInALoopHeaderIsPartOfTheHeader) {
  std::string py =
      "def test_a(self):\n"
      "    for x in xs[1:]:\n"
      "        self.assertTrue(x)\n"
      "    for y in f()[1:]:\n"
      "        self.assertTrue(y)\n"
      "    for z in m[0][1:]:\n"
      "        self.assertTrue(z)\n";
  EXPECT_EQ(
      StatementReport(kPy, py, absl::StrReplaceAll(py, {{"xs[1:]", "xs[2:]"}})),
      "  changed expected value at tools/foo_test.py:2\n"
      "    -     for x in xs[1:]:\n"
      "    +     for x in xs[2:]:\n");
  EXPECT_EQ(StatementReport(kPy, py,
                            absl::StrReplaceAll(py, {{"f()[1:]", "f()[2:]"}})),
            "  changed expected value at tools/foo_test.py:4\n"
            "    -     for y in f()[1:]:\n"
            "    +     for y in f()[2:]:\n");
  EXPECT_EQ(StatementReport(kPy, py,
                            absl::StrReplaceAll(py, {{"[0][1:]", "[0][2:]"}})),
            "  changed expected value at tools/foo_test.py:6\n"
            "    -     for z in m[0][1:]:\n"
            "    +     for z in m[0][2:]:\n");
  std::string cc = "#define UNDER(v) _(v)\nTEST(P, U) {\n  Use();\n}\n";
  EXPECT_EQ(StatementReport(kCc, cc, absl::StrReplaceAll(cc, {{"_(v)", "0"}})),
            "  removed assertion at dcfs/foo_test.cc:1 in #define UNDER\n"
            "    - #define UNDER(v) _(v)\n");
  // Two functions that lose the same text are one finding each.
  std::string two =
      "void A() {\n  EXPECT_EQ(y, 5);\n}\nvoid B() {\n  EXPECT_EQ(y, 5);\n}\n";
  EXPECT_EQ(StatementReport(kCc, two, "void A() {\n}\nvoid B() {\n}\n"),
            "  removed assertion at dcfs/foo_test.cc:2 in A\n"
            "    -   EXPECT_EQ(y, 5);\n"
            "  removed assertion at dcfs/foo_test.cc:5 in B\n"
            "    -   EXPECT_EQ(y, 5);\n");
}

// A loop with no assertion in a helper has nothing to weaken: its header and
// rows are no statements, in a test case they are (see
// ALoopInATestCaseIsJudgedWhateverItsBodyHolds). A tuple of rows takes a row
// like a list does.
TEST(WeakensStatements, ALoopWithNoAssertionInAHelperIsNotJudged) {
  std::string cc =
      "void Fill() {\n  for (int c : {1, 2}) {\n    Use(c);\n  }\n}\n"
      "TEST(P, U) {\n  EXPECT_EQ(y, 5);\n}\n";
  EXPECT_EQ(StatementReport(kCc, cc,
                            absl::StrReplaceAll(cc, {{"for (int c : {1, 2}) {",
                                                      "for (int c : {1}) {"}})),
            "");
  EXPECT_EQ(
      StatementReport(kCc, cc,
                      absl::StrReplaceAll(cc, {{"  for (int c : {1, 2}) {\n"
                                                "    Use(c);\n  }\n",
                                                ""}})),
      "");
  std::string py =
      "def test_a(self):\n"
      "    for x in ((\"a\", 1), (\"b\", 2)):\n"
      "        self.assertTrue(x)\n"
      "    for y in ys:\n"
      "        use(y)\n";
  EXPECT_EQ(
      StatementReport(kPy, py,
                      absl::StrReplaceAll(
                          py, {{"(\"b\", 2))", "(\"b\", 2), (\"c\", 3))"}})),
      "");
  EXPECT_EQ(
      StatementReport(kPy, py, absl::StrReplaceAll(py, {{"in ys", "in zs"}})),
      "  changed expected value at tools/foo_test.py:4\n"
      "    -     for y in ys:\n"
      "    +     for y in zs:\n");
}

// A text and what a commit makes of it.
struct Rewrite {
  std::string from;
  std::string to;
};

// One exact value for another is no weakening wherever the value stands: the
// first is the change of bbbf586, whose step lost its shell script.
TEST(WeakensStrict, AnExactValueInsideAnExactOneMayChange) {
  for (const auto &[from, to] : std::vector<Rewrite>{
           {.from = "  EXPECT_THAT(commands,\n"
                    "              ElementsAre(\"python3 -I gate.py run \"\n"
                    "                          \"//t:check -- "
                    "--base=\\\"$B\\\"\"));",
            .to = "  EXPECT_THAT(\n"
                  "      commands,\n"
                  "      ElementsAre(\"run: python3 -I gate.py run \"\n"
                  "                  \"//t:check -- --base=\\\"$B\\\"\"));"},
           {.from = "  EXPECT_THAT(f(1), IsOkAndHolds(false));",
            .to = "  EXPECT_THAT(f(1), IsOkAndHolds(true));"},
           {.from = "  EXPECT_THAT(x, Pair(1, Optional(\"a\")));",
            .to = "  EXPECT_THAT(x, Pair(2, Optional(\"b\")));"},
           {.from = "  EXPECT_THAT(x, testing::UnorderedElementsAre(1, 2));",
            .to = "  EXPECT_THAT(x, ::testing::UnorderedElementsAre(1, 3));"},
           {.from = "  EXPECT_THAT(x, IsEmpty());",
            .to = "  EXPECT_THAT(x, ElementsAre(\"a\"));"},
           {.from = R"(  EXPECT_THAT(x, ElementsAre("a", "b"));)",
            .to = R"(  EXPECT_THAT(x, ElementsAre("a", "c", "b"));)"},
           {.from = R"(  EXPECT_EQ(x, absl::StrCat("a", k, "b"));)",
            .to = R"(  EXPECT_EQ(x, absl::StrCat("c", k, "d", "e"));)"},
           {.from = "  EXPECT_THAT(x, ElementsAre(absl::StrCat(\"a\", k)));",
            .to = "  EXPECT_THAT(x, ElementsAre(absl::StrCat(\"b\", k)));"},
           {.from = "  EXPECT_EQ(absl::StrCat(\"a\", k), x);",
            .to = "  EXPECT_EQ(absl::StrCat(\"b\", k), x);"},
           {.from = "  EXPECT_THAT(x, IsOkAndHolds(Bio{.reads = 1}));",
            .to = "  EXPECT_THAT(x, IsOkAndHolds(Bio{.reads = 2, .n = 8}));"},
           {.from = "  EXPECT_EQ(StatusToErrno(s), EIO);",
            .to = "  EXPECT_EQ(StatusToErrno(s), ENOSPC);"},
           {.from = "  EXPECT_EQ(x.error, 0);",
            .to = "  EXPECT_EQ(x.error, -EIO);"},
           {.from = "  EXPECT_EQ(x, kLimit);", .to = "  EXPECT_EQ(x, 64);"},
           {.from = "  EXPECT_EQ(x.error, -EIO);",
            .to = "  EXPECT_EQ(x.error, 0);"},
           {.from = "  EXPECT_THAT(s, StatusIs(absl::StatusCode::kInternal));",
            .to =
                "  EXPECT_THAT(s, StatusIs(absl::StatusCode::kNotFound));"}}) {
    EXPECT_EQ(CaseChange(from, to), "") << from << " to " << to;
  }
}

// An assertion that accepts less than before is no weakening.
TEST(WeakensStrict, AStricterAssertionIsFree) {
  for (const auto &[from, to] : std::vector<Rewrite>{
           {.from = "  EXPECT_THAT(s, HasSubstr(\"-y\"));",
            .to = R"(  EXPECT_THAT(s, HasSubstr("then " "fsck -y"));)"},
           {.from = R"(  EXPECT_THAT(s, HasSubstr("a\tb"));)",
            .to = "  EXPECT_THAT(s, HasSubstr(R\"(xa\tb)\" \"a\\tb\"));"},
           {.from = "  EXPECT_THAT(s, HasSubstr(\"b\"));",
            .to = "  EXPECT_EQ(s, \"abc\");"},
           {.from = "  EXPECT_THAT(s, HasSubstr(\"b\"));",
            .to = "  EXPECT_THAT(s, StartsWith(\"ab\"));"},
           {.from = "  EXPECT_THAT(s, StartsWith(\"a\"));",
            .to = "  EXPECT_THAT(s, StartsWith(\"ab\"));"},
           {.from = "  EXPECT_THAT(s, EndsWith(\"b\"));",
            .to = "  EXPECT_THAT(s, EndsWith(\"ab\"));"},
           {.from = "  EXPECT_THAT(p, ElementsAre(HasSubstr(\"b\")));",
            .to = "  EXPECT_THAT(p, ElementsAre(\"abc\"));"},
           {.from = "  EXPECT_THAT(s, IsOk());",
            .to = "  EXPECT_THAT(s, IsOkAndHolds(1u));"},
           {.from = "  EXPECT_THAT(s, Not(IsOk()));",
            .to = "  EXPECT_THAT(s, AllOf(Not(IsOk()), StatusIs(_, Has(x))));"},
           {.from = "  EXPECT_THAT(s, AllOf(HasSubstr(\"a\"), Has(x)));",
            .to = "  EXPECT_THAT(s, AllOf(Has(x), HasSubstr(\"ab\")));"},
           {.from = "  EXPECT_THAT(s, StatusIs(_, HasSubstr(\"a\")));",
            .to = "  EXPECT_THAT(s, StatusIs(_, AllOf(HasSubstr(\"a\"), "
                  "HasSubstr(\"b\"))));"},
           {.from = "  EXPECT_THAT(s, StatusIs(kA));",
            .to = "  EXPECT_THAT(s, StatusIs(kA, HasSubstr(\"b\")));"},
           {.from = "  EXPECT_NE(x, 0);", .to = "  EXPECT_EQ(x, 124);"},
           {.from = "  EXPECT_NE(x, \"a\");",
            .to = "  EXPECT_EQ(x, \"b\");"}}) {
    EXPECT_EQ(CaseChange(from, to), "") << from << " to " << to;
  }
}

// What the text does not show to be as strict stays a finding.
TEST(WeakensStrict, ALooserAssertionStaysAFinding) {
  for (const auto &[from, to] : std::vector<Rewrite>{
           // An element, a condition or a part of the text gone.
           {.from = R"(  EXPECT_THAT(x, ElementsAre("a", "b"));)",
            .to = "  EXPECT_THAT(x, ElementsAre(\"a\"));"},
           {.from = "  EXPECT_THAT(x, ElementsAre(\"a\"));",
            .to = "  EXPECT_THAT(x, IsEmpty());"},
           {.from = "  EXPECT_THAT(x, ElementsAre(\"a\"));",
            .to = "  EXPECT_THAT(x, ElementsAre(\"a\", _));"},
           {.from = "  EXPECT_THAT(x, ElementsAre(\"a\"));",
            .to = "  EXPECT_THAT(x, ElementsAre(_));"},
           {.from = "  EXPECT_THAT(x, ElementsAre(\"abc\"));",
            .to = "  EXPECT_THAT(x, ElementsAre(HasSubstr(\"b\")));"},
           {.from =
                R"(  EXPECT_THAT(s, AllOf(HasSubstr("a"), HasSubstr("b")));)",
            .to = "  EXPECT_THAT(s, HasSubstr(\"a\"));"},
           {.from = "  EXPECT_THAT(s, StatusIs(kA, HasSubstr(\"b\")));",
            .to = "  EXPECT_THAT(s, StatusIs(kA));"},
           {.from = "  EXPECT_THAT(s, StatusIs(kA));",
            .to = "  EXPECT_THAT(s, StatusIs(_));"},
           {.from = "  EXPECT_THAT(s, IsOkAndHolds(1));",
            .to = "  EXPECT_THAT(s, IsOk());"},
           {.from = "  EXPECT_EQ(x, absl::StrCat(\"a\", k));",
            .to = "  EXPECT_EQ(x, absl::StrCat(\"a\"));"},
           {.from = "  EXPECT_EQ(x, Bio({.reads = 1}));",
            .to = "  EXPECT_EQ(x, Bio({.reads = 2}));"},
           // A part of a text that is another text, or shorter.
           {.from = "  EXPECT_THAT(s, HasSubstr(\"abc\"));",
            .to = "  EXPECT_THAT(s, HasSubstr(\"b\"));"},
           {.from = "  EXPECT_THAT(s, HasSubstr(\"abc\"));",
            .to = "  EXPECT_THAT(s, HasSubstr(\"abd\"));"},
           {.from = "  EXPECT_THAT(s, HasSubstr(\"n\"));",
            .to = R"(  EXPECT_THAT(s, HasSubstr("\n"));)"},
           {.from = "  EXPECT_THAT(s, StartsWith(\"b\"));",
            .to = "  EXPECT_THAT(s, HasSubstr(\"ab\"));"},
           {.from = "  EXPECT_THAT(s, StartsWith(\"b\"));",
            .to = "  EXPECT_THAT(s, StartsWith(\"ab\"));"},
           {.from = "  EXPECT_THAT(s, EndsWith(\"a\"));",
            .to = "  EXPECT_THAT(s, EndsWith(\"ab\"));"},
           {.from = "  EXPECT_THAT(s, HasSubstr(k));",
            .to = "  EXPECT_THAT(s, HasSubstr(j));"},
           // A matcher that is no conjunction.
           {.from = "  EXPECT_THAT(x, Contains(\"a\"));",
            .to = "  EXPECT_THAT(x, Contains(\"b\"));"},
           {.from = "  EXPECT_THAT(x, Not(HasSubstr(\"a\")));",
            .to = "  EXPECT_THAT(x, Not(HasSubstr(\"ab\")));"},
           {.from = "  EXPECT_THAT(x, AnyOf(1, 2));",
            .to = "  EXPECT_THAT(x, AnyOf(1, 2, 3));"},
           {.from = "  EXPECT_NE(x, 0);", .to = "  EXPECT_NE(x, 1);"},
           {.from = "  EXPECT_NE(x, 1);", .to = "  EXPECT_EQ(x, 1);"},
           {.from = "  EXPECT_NE(x, 1);", .to = "  EXPECT_EQ(x, 01);"},
           {.from = "  EXPECT_NE(x, k);", .to = "  EXPECT_EQ(x, 1);"},
           // Another subject, and an unknown value.
           {.from = "  EXPECT_THAT(x, ElementsAre(\"a\"));",
            .to = "  EXPECT_THAT(y, ElementsAre(\"a\"));"},
           {.from = "  EXPECT_EQ(Run(\"a\"), 1);",
            .to = "  EXPECT_EQ(Run(\"b\"), 1);"},
           {.from = "  EXPECT_THAT(x, ElementsAre(a));",
            .to = "  EXPECT_THAT(x, ElementsAre(b));"},
           {.from = "  EXPECT_THAT(x, ElementsAre(f(1)));",
            .to = "  EXPECT_THAT(x, ElementsAre(f(2)));"},
           {.from = "  EXPECT_THAT(x, ElementsAre(a[1]));",
            .to = "  EXPECT_THAT(x, ElementsAre(a[2]));"},
           // Another constant tested against the same value.
           {.from = "  EXPECT_EQ(kSize, 64);", .to = "  EXPECT_EQ(kMax, 64);"},
           {.from = "  EXPECT_EQ(absl::StrCat(Op::kRead), \"Read\");",
            .to = R"(  EXPECT_EQ(absl::StrCat("Read"), "Read");)"},
           {.from = "  EXPECT_EQ(kSize, (Bio{.reads = 1, .n = Op::kRead}));",
            .to = "  EXPECT_EQ(kMax, (Bio{.reads = 1, .n = Op::kRead}));"},
           // A literal pins what the product's own constant would not.
           {.from = "  EXPECT_EQ(x, 64);",
            .to = "  EXPECT_EQ(x, kBytesPerEntry);"},
           {.from = "  EXPECT_EQ(x, 64);", .to = "  EXPECT_EQ(x, MAX_SIZE);"},
           {.from = "  EXPECT_THAT(x, ElementsAre(1, 64));",
            .to = "  EXPECT_THAT(x, ElementsAre(1, Table::kSize));"},
           {.from = "  EXPECT_THAT(x, IsOkAndHolds(Bio{.reads = 1}));",
            .to = "  EXPECT_THAT(x, IsOkAndHolds(Bio{.reads = kReads}));"},
           {.from = "  EXPECT_EQ(x, absl::StrCat(\"a\", k));",
            .to = "  EXPECT_EQ(x, absl::StrCat(kPrefix, k));"},
           {.from = "  EXPECT_EQ(kSize, 64);",
            .to = "  EXPECT_EQ(kSize, kPage);"},
           // A comparison of a thing with itself.
           {.from = "  EXPECT_EQ(kSize, 64);",
            .to = "  EXPECT_EQ(kSize, kSize);"},
           {.from = "  EXPECT_EQ(64, kSize);",
            .to = "  EXPECT_EQ(kSize, kSize);"},
           {.from = "  EXPECT_THAT(kSize, 64);",
            .to = "  EXPECT_THAT(kSize, Eq(kSize));"},
           {.from = "  EXPECT_THAT(kSize, Eq(64));",
            .to = "  EXPECT_THAT(kSize, kSize);"}}) {
    EXPECT_THAT(CaseChange(from, to), HasSubstr("changed expected value"))
        << from << " to " << to;
  }
  EXPECT_THAT(CaseChange("  EXPECT_THAT(x, ElementsAre(\"a\"));",
                         "  if (y) EXPECT_THAT(x, ElementsAre(\"b\"));"),
              HasSubstr("changed expected value"));
  EXPECT_THAT(CaseChange("  EXPECT_CALL(m, F(1));", "  EXPECT_CALL(m, F(2));"),
              HasSubstr("changed expected value"));
}

// An assertion with the subject x, or another subject, and what it wants.
struct Wanted {
  std::string from;
  std::string to;
  std::string subject = "x";
  std::string name = "EXPECT_THAT";
};

bool IsWantedAsStrict(const Wanted &wanted) {
  return IsAsStrict(
      {.name = wanted.name, .args = {wanted.subject, wanted.from}},
      {.name = wanted.name, .args = {wanted.subject, wanted.to}});
}

TEST(WeakensStrict, FormsThatAreAsStrict) {
  for (const Wanted &wanted : std::vector<Wanted>{
           {.from = "StrCat('a', k)", .to = "StrCat('b', k)"},
           {.from = "StrEq(\"a\")", .to = "\"b\""},
           {.from = "Eq(['a', (1, 2)])", .to = "Eq(['b', (1, 3)])"},
           {.from = "HasSubstr(r'a')", .to = "HasSubstr(r'\\qa')"},
           {.from = "HasSubstr(\"a\")", .to = "EndsWith(\"ab\")"},
           {.from = "my_ns::kA", .to = "my_ns::kB"},
           {.from = "u8\"a\"", .to = "u8\"b\""},
           {.from = "0", .to = "E2BIG"},
           {.from = "Not(Eq(1))", .to = "0"}}) {
    EXPECT_TRUE(IsWantedAsStrict(wanted)) << wanted.from << " " << wanted.to;
  }
}

TEST(WeakensStrict, FormsThatAreNotShownToBeAsStrict) {
  for (const Wanted &wanted : std::vector<Wanted>{
           // Text that is no whole value, or not one that is read here.
           {.from = "ElementsAre(1", .to = "ElementsAre(2"},
           {.from = "f(1)(2)", .to = "f(1)(3)"},
           {.from = "y + 'a'", .to = "y + 'b'"},
           {.from = "a + b{1}", .to = "a + b{2}"},
           {.from = "(1 + y)", .to = "(2 + y)"},
           {.from = "-", .to = "1"},
           {.from = "key", .to = "1"},
           {.from = "1", .to = "key"},
           {.from = R"(HasSubstr("\q"))", .to = R"(HasSubstr("a\q"))"},
           {.from = "f(fooR\"(a)\")", .to = "f(foo_R\"(a)\")"},
           // Another shape.
           {.from = "Eq({1})", .to = "Eq(Bio{1})"},
           {.from = "Eq(Bio{1})", .to = "Eq(Bio(1))"},
           {.from = "Eq([1])", .to = "Eq((1))"},
           {.from = "Eq([[1]])", .to = "Eq([1])"},
           {.from = "Eq([1])", .to = "Eq([[1]])"},
           {.from = "ElementsAre([1])", .to = "ElementsAre([f(1)])"},
           {.from = "ElementsAre({f(1)})", .to = "ElementsAre({f(2)})"},
           {.from = "Eq({1: 2})", .to = "Eq({f(1)})"},
           {.from = "Eq({1: 2})", .to = "Eq({f(1): 2})"},
           {.from = "Eq({1: 2})", .to = "Eq({1: f(2)})"},
           // Another number of arguments, or a part that is looser.
           {.from = "Eq(1)", .to = "Eq(1, 2)"},
           {.from = "Eq(1, 2)", .to = "Eq(1)"},
           {.from = "FieldsAre(1)", .to = "FieldsAre(1, 2)"},
           {.from = "Pair(1, a)", .to = "Pair(1, b)"},
           {.from = "StatusIs()", .to = "StatusIs(kA)"},
           {.from = "StatusIs(kA, HasSubstr(\"a\"))",
            .to = "StatusIs(kA, HasSubstr(\"b\"))"},
           {.from = "HasSubstr(\"a\", 1)", .to = "HasSubstr(\"ab\", 1)"},
           {.from = "HasSubstr(\"a\")", .to = "HasSubstr(\"ab\", 1)"},
           {.from = "HasSubstr(\"a\")", .to = "StrCaseEq(\"ab\")"},
           {.from = "EndsWith(\"b\")", .to = "HasSubstr(\"ab\")"},
           {.from = "StrCaseEq(\"b\")", .to = "\"b\""},
           {.from = "IsOk()", .to = "Holds(1)"},
           // "Not" a value, and a value that may be the same.
           {.from = "Not(Eq(1), 2)", .to = "0"},
           {.from = "Not(Eq(1))", .to = "Eq(0, 2)"},
           {.from = "Not(y + 1)", .to = "0"},
           {.from = "Not(HasSubstr(\"a\"))", .to = "\"b\""},
           {.from = "Not(Eq(1, 2))", .to = "0"},
           {.from = "Not(\"a\")", .to = "\"a\""},
           {.from = "Not(\"a\")", .to = "1"},
           {.from = "Not(1)", .to = "1"},
           {.from = "Not(1)", .to = "0x1"},
           // A subject that is a value itself.
           {.from = "y + 1", .to = "2", .subject = "'a'"},
           {.from = "kA", .to = "kB", .subject = "R\"(a)\""},
           {.from = "kA", .to = "kB", .subject = "StrCat(\"a\", 1)"},
           {.from = "Eq(1, 2)", .to = "Eq(1, 3)", .subject = "kA"}}) {
    EXPECT_FALSE(IsWantedAsStrict(wanted)) << wanted.from << " " << wanted.to;
  }
}

// A statement that only another literal frees keeps the partner that is free
// of it: a stricter pairing does not take it first.
TEST(WeakensStrict, AFreeStatementIsNotTakenByAStricterPairing) {
  EXPECT_EQ(CaseChange("  EXPECT_THAT(x, IsOk());\n  EXPECT_TRUE(x.ok() || y);",
                       "  EXPECT_THAT(x, IsOkAndHolds(1));\n"
                       "  EXPECT_FALSE(x.ok() || y);"),
            "");
}

// An assertion that goes stays a finding, in a helper too, when the change
// beside it is free.
TEST(WeakensStrict, AFreeChangeHidesNoLostAssertion) {
  constexpr char kBefore[] =
      "void Check(int x) {\n  EXPECT_THAT(F(x), ElementsAre(\"a\"));\n"
      "  EXPECT_TRUE(G(x));\n}\n";
  std::string after = absl::StrReplaceAll(
      kBefore, {{"\"a\"", "\"b\""}, {"  EXPECT_TRUE(G(x));\n", ""}});
  EXPECT_THAT(StatementReport("dcfs/foo_test.cc", kBefore, after),
              HasSubstr("EXPECT_TRUE(G(x))"));
  EXPECT_THAT(CaseChange("  EXPECT_THAT(x, ElementsAre(\"a\"));\n"
                         "  EXPECT_TRUE(y);",
                         "  EXPECT_THAT(x, ElementsAre(\"b\"));"),
              HasSubstr("EXPECT_TRUE(y)"));
}

// A statement that the end of the file cuts off is as strict as none.
TEST(WeakensStrict, ACutStatementStaysAFinding) {
  constexpr char kBefore[] =
      "TEST(A, B) {\n  EXPECT_THAT(x, ElementsAre(1));\n}\n";
  EXPECT_THAT(StatementReport("dcfs/foo_test.cc", kBefore,
                              "TEST(A, B) {\n  EXPECT_THAT(x, ElementsAre(2)"),
              HasSubstr("EXPECT_THAT(x, ElementsAre(1))"));
}

TEST(WeakensStrict, PythonValuesAreReadAlike) {
  auto change = [](const std::string &from, const std::string &to) {
    return StatementReport(kPy, absl::StrCat("def test_a(self):\n", from, "\n"),
                           absl::StrCat("def test_a(self):\n", to, "\n"));
  };
  for (const auto &[from, to] : std::vector<Rewrite>{
           {.from = "    self.assertEqual((1, [\n        \"a \"\n"
                    "        \"b\"]), (code, out))",
            .to = "    self.assertEqual((1, [\n        \"a \"\n"
                  "        \"c\"]), (code, out))"},
           {.from = R"(    self.assertEqual(jobs, {"a", "b"}))",
            .to = R"(    self.assertEqual(jobs, {"a", "b", "c"}))"},
           {.from = "    self.assertEqual(x, {\"a\": 1})",
            .to = R"(    self.assertEqual(x, {"a": 2, "b": 1}))"},
           {.from = "    self.assertEqual([dict(id=\"F1\", n=1)], found)",
            .to = "    self.assertEqual([dict(id=\"F2\", n=1)], found)"},
           {.from = "    self.assertEqual(x, None)",
            .to = "    self.assertEqual(x, 3)"},
           {.from = "    self.assertNotEqual(rc, 0)",
            .to = "    self.assertEqual(rc, 124)"}}) {
    EXPECT_EQ(change(from, to), "") << from << " to " << to;
  }
  for (const auto &[from, to] : std::vector<Rewrite>{
           {.from = R"(    self.assertEqual(frozenset({"a", "b"}), x))",
            .to = "    self.assertEqual(frozenset({\"a\"}), x)"},
           {.from = "    self.assertEqual(x, 1)",
            .to = "    self.assertEqual(x, ANY)"},
           {.from = "    self.assertEqual(x, [NAME, 2])",
            .to = "    self.assertEqual(x, [ANY, 2])"},
           {.from = "    self.assertIn(\"a\", x)",
            .to = "    self.assertIn(\"ab\", x)"},
           {.from = "    self.assertEqual(x, sorted([1, 2]))",
            .to = "    self.assertEqual(x, sorted([1, 3]))"},
           {.from = "    self.assertEqual(x, [f(1)])",
            .to = "    self.assertEqual(x, [g(1)])"}}) {
    EXPECT_THAT(change(from, to), HasSubstr("changed expected value"))
        << from << " to " << to;
  }
}

// A docstring expects nothing; a string that is an argument may.
TEST(WeakensStatements, ADocstringIsNoExpectedValue) {
  EXPECT_EQ(StatementReport(kPy,
                            "def helper():\n    \"\"\"The first\n"
                            "    \"quoted\" line.\"\"\"\n    return 1\n",
                            "def helper():\n    \"\"\"The other\n"
                            "    \"told\" line.\"\"\"\n    return 1\n"),
            "");
  // One in tabs, one at the end of the file, and a string that does something.
  EXPECT_EQ(StatementReport(kPy, "def f():\n\t'One.'\n\tuse(1)\n'Two.'",
                            "def f():\n\t'Six.'\n\tuse(1)\n'Ten.'"),
            "");
  EXPECT_THAT(StatementReport(kPy, "'one'.join(x)\n", "'two'.join(x)\n"),
              HasSubstr("changed expected value"));
  // A docstring that goes does not stand for a value that comes.
  EXPECT_EQ(StatementReport(kPy,
                            "def f():\n    \"\"\"One.\"\"\"\n    use(1)\n"
                            "WANT = (\n    1,\n)\n",
                            "def f():\n    use(1)\n"
                            "WANT = (\n    1,\n    \"two\",\n)\n"),
            "");
  // A value that goes is judged against a docstring that comes, as against any
  // other line.
  EXPECT_THAT(StatementReport(kPy, "WANT = (\n    1,\n    \"two\"\n)\n",
                              "\"New.\"\nWANT = (\n    1,\n)\n"),
              HasSubstr("changed expected value"));
  EXPECT_THAT(StatementReport(kPy, "WANT = (\n    \"one\"\n)\n",
                              "WANT = (\n    \"two\"\n)\n"),
              HasSubstr("changed expected value"));
  EXPECT_THAT(StatementReport(kPy, "WANT = \\\n    \"one\"\n",
                              "WANT = \\\n    \"two\"\n"),
              HasSubstr("changed expected value"));
}

constexpr char kBuild[] = "tools/BUILD.bazel";

// A quote with a backslash before it, or a string over lines, that holds a
// bracket does not hide the targets below it from the check.
TEST(WeakensBuild, ABracketInAQuotedCommandHidesNoTargetBelow) {
  for (std::string_view command : {R"("""echo '(' > $@""")", "\"\n\"x\"",
                                   R"("sed -e 's/ x=\"[^\"]*\"//' $< > $@")",
                                   "\"\"\"cat > $@ <<'E'\nf(\nit's\n\"\"\"",
                                   "\"\"\"cat <<'E'\n)]\n\"\"\" + \"b\""}) {
    std::string before = absl::StrCat(
        "genrule(\n    name = \"g\",\n    cmd = ", command,
        ",\n)\n\ncc_test(\n    name = \"t\",\n    size = \"small\",\n)\n");
    EXPECT_THAT(StatementReport(kBuild, before,
                                absl::StrReplaceAll(
                                    before, {{"    size = \"small\",\n",
                                              "    size = \"small\",\n"
                                              "    tags = [\"manual\"],\n"}})),
                HasSubstr("+     tags = [\"manual\"],"))
        << command;
  }
}

// ---- The lists that tests are made from (weakens_rosters.h) ----------------

// The diff of `edits`: every old line removed and every new one added.
std::string WholeDiff(const std::vector<FileEdit> &edits) {
  std::string diff;
  for (const FileEdit &edit : edits) {
    auto lines = [](std::string_view text) {
      return absl::c_count(text, '\n');
    };
    absl::StrAppend(&diff, "diff --git a/", edit.path, " b/", edit.path,
                    "\n--- a/", edit.path, "\n+++ b/", edit.path, "\n@@ -1,",
                    lines(edit.before), " +1,", lines(edit.after), " @@\n");
    for (auto [text, marker] :
         {std::pair<std::string_view, std::string_view>(edit.before, "-"),
          {edit.after, "+"}}) {
      for (std::string_view line :
           absl::StrSplit(text, '\n', absl::SkipEmpty())) {
        absl::StrAppend(&diff, marker, line, "\n");
      }
    }
  }
  return diff;
}

// The report of a commit that makes `edits`.
absl::StatusOr<WeakensReport> CheckWhole(
    const std::vector<FileEdit> &edits, std::string message = "1.1: change\n") {
  ScriptedRunner runner = EditCommit(edits, std::move(message));
  runner
      .answers[absl::StrCat("git diff-tree -p -U0 --no-commit-id "
                            "--no-renames --root ",
                            kLast)] = Exit(0, WholeDiff(edits));
  return CheckWeakens(runner, MakeOptions());
}

// The names of what `edits` take from the lists that tests are made from, or
// the error of the check.
std::vector<std::string> LostFromRosters(
    const std::vector<FileEdit> &edits,
    const absl::flat_hash_map<std::string, CommandResult> &more = {}) {
  ScriptedRunner runner = EditCommit(edits);
  runner
      .answers[absl::StrCat("git diff-tree -p -U0 --no-commit-id "
                            "--no-renames --root ",
                            kLast)] = Exit(0, WholeDiff(edits));
  std::string bzl_files;
  for (const FileEdit &edit : edits) {
    if (edit.path.ends_with(".bzl")) {
      absl::StrAppend(&bzl_files, edit.path, "\n");
    }
    runner.answers[ShowBase(edit.path)] = Exit(0, edit.before);
  }
  runner.answers[absl::StrCat("git ls-tree -r --name-only ", kLast)] =
      Exit(0, bzl_files);
  for (const auto &[command, answer] : more) runner.answers[command] = answer;
  absl::StatusOr<WeakensReport> report = CheckWeakens(runner, MakeOptions());
  if (!report.ok()) return {report.status().ToString()};
  std::vector<std::string> names;
  for (const WeakensCommit &commit : report->commits) {
    for (const WeakensFinding &finding : commit.findings) {
      if (finding.from_roster) names.push_back(finding.name);
    }
  }
  return names;
}

// The same for one BUILD file.
std::vector<std::string> LostFrom(std::string before, std::string after) {
  return LostFromRosters(
      {Edit("a/BUILD.bazel", std::move(before), std::move(after))});
}

constexpr char kLoop[] =
    "[cc_test(\n    name = \"t_\" + c,\n) for c in CASES]\n";

TEST(WeakensRosters, AnEntryLostFromAListOfTestsIsAFinding) {
  for (const auto &[before, after] :
       std::vector<std::pair<std::string, std::string>>{
           // Written in the comprehension.
           {"[cc_test(name = \"t_\" + c) for c in [\n    \"x\",\n    "
            "\"y\",\n]]\n",
            "[cc_test(name = \"t_\" + c) for c in [\n    \"x\",\n]]\n"},
           {"[\n    cc_test(\n        name = c,\n    )\n    for c in (\"x\", "
            "\"y\")\n]\n",
            "[\n    cc_test(\n        name = c,\n    )\n    for c in "
            "(\"x\",)\n]\n"},
           // A constant, on one line or many, and one that it is made from.
           {absl::StrCat("CASES = [\"x\", \"y\"]\n", kLoop),
            absl::StrCat("CASES = [\"x\"]\n", kLoop)},
           {absl::StrCat("CASES = [\n    \"x\",\n    \"y\",\n]\n", kLoop),
            absl::StrCat("CASES = [\n    \"x\",\n]\n", kLoop)},
           {absl::StrCat("MORE = [\"y\"]\nCASES = [\"x\"] + MORE\n", kLoop),
            absl::StrCat("MORE = []\nCASES = [\"x\"] + MORE\n", kLoop)},
           {absl::StrCat("MORE = [\"y\"]\nCASES = [m for m in MORE]\n", kLoop),
            absl::StrCat("MORE = []\nCASES = [m for m in MORE]\n", kLoop)},
           // A dict, through a function or a method, and a tuple.
           {"CASES = {\"x\": [\"1\"], \"y\": [\"2\"]}\n"
            "[cc_test(name = c, size = s) for c, s in CASES.items()]\n",
            "CASES = {\"x\": [\"1\"]}\n"
            "[cc_test(name = c, size = s) for c, s in CASES.items()]\n"},
           {"CASES = [(\"x\", 1), (\"y\", 2)]\n"
            "[cc_test(name = c) for c, n in sorted(CASES)]\n",
            "CASES = [(\"x\", 1)]\n"
            "[cc_test(name = c) for c, n in sorted(CASES)]\n"},
           // The second loop of one comprehension.
           {"[cc_test(name = a + b) for a in [\"p\"] for b in [\"x\", "
            "\"y\"]]\n",
            "[cc_test(name = a + b) for a in [\"p\"] for b in [\"x\"]]\n"},
           // The sources of a test by the name of a constant.
           {"CASES = [\"x\", \"y\"]\ncc_test(\n    name = \"t\",\n    srcs = "
            "CASES,\n"
            ")\n",
            "CASES = [\"x\"]\ncc_test(\n    name = \"t\",\n    srcs = "
            "CASES,\n)\n"},
           {"CASES = [\"x\", \"y\"]\ntest_suite(\n    name = \"t\",\n    tests "
            "= "
            "CASES,\n)\n",
            "CASES = [\"x\"]\ntest_suite(\n    name = \"t\",\n    tests = "
            "CASES,\n"
            ")\n"},
       }) {
    EXPECT_THAT(LostFrom(before, after), ElementsAre("y")) << before;
    EXPECT_THAT(LostFrom(after, before), IsEmpty()) << before;
  }
}

TEST(WeakensRosters, AListThatMakesNoTestIsNone) {
  for (const auto &[before, after] :
       std::vector<std::pair<std::string, std::string>>{
           {"CASES = [\"x\", \"y\"]\n", "CASES = [\"x\"]\n"},
           {"[cc_library(name = c) for c in [\"x\", \"y\"]]\n",
            "[cc_library(name = c) for c in [\"x\"]]\n"},
           // The loop is inside an attribute that says what the test needs.
           {"cc_test(\n    name = \"t\",\n    deps = [d for d in [\"x\", "
            "\"y\"]],\n"
            ")\n",
            "cc_test(\n    name = \"t\",\n    deps = [d for d in "
            "[\"x\"]],\n)\n"},
           {"CASES = [\"x\", \"y\"]\ncc_test(\n    name = \"t\",\n    deps = "
            "CASES,\n"
            ")\n",
            "CASES = [\"x\"]\ncc_test(\n    name = \"t\",\n    deps = "
            "CASES,\n)\n"},
       }) {
    EXPECT_THAT(LostFrom(before, after), IsEmpty()) << before;
  }
}

TEST(WeakensRosters, AnEntryThatOnlyMovedIsFree) {
  // To another place, to another line, and to another list.
  EXPECT_THAT(
      LostFrom(absl::StrCat("CASES = [\"x\", \"y\"]\n", kLoop),
               absl::StrCat("CASES = [\n    \"y\",\n    \"x\",\n]\n", kLoop)),
      IsEmpty());
  std::string more = "[sh_test(name = m) for m in MORE]\n";
  EXPECT_THAT(
      LostFrom(absl::StrCat("CASES = [\"x\", \"y\"]\nMORE = []\n", kLoop, more),
               absl::StrCat("CASES = [\"x\"]\nMORE = [\"y\"]\n", kLoop, more)),
      IsEmpty());
  // To the list of another file, and of a constant with another name.
  EXPECT_THAT(
      LostFromRosters({Edit("a/BUILD.bazel",
                            absl::StrCat("CASES = [\"x\", \"y\"]\n", kLoop),
                            absl::StrCat("CASES = [\"x\"]\n", kLoop)),
                       Edit("b/BUILD.bazel", "MORE = [\"z\"]\n" + more,
                            "OTHER = [\"z\", \"y\"]\n"
                            "[sh_test(name = m) for m in OTHER]\n")}),
      IsEmpty());
}

TEST(WeakensRosters, AMoveToAListThatMakesNoTestIsALoss) {
  EXPECT_THAT(
      LostFrom(absl::StrCat("CASES = [\"x\", \"y\"]\n", kLoop),
               absl::StrCat("CASES = [\"x\"]\nBROKEN = [\"y\"]\n", kLoop)),
      ElementsAre("y"));
}

TEST(WeakensRosters, OneOfTwoEqualEntriesGoneIsALoss) {
  std::string loops =
      "[cc_test(name = a) for a in A]\n[sh_test(name = b) for b in B]\n";
  EXPECT_THAT(LostFrom("A = [\"x\"]\nB = [\"x\"]\n" + loops,
                       "A = [\"x\"]\nB = []\n" + loops),
              ElementsAre("x"));
}

TEST(WeakensRosters, AnEntryThatOnlyGotAnotherNameIsFree) {
  std::string loop = "[cc_test(name = c) for c, m in CASES.items()]\n";
  EXPECT_THAT(
      LostFrom(
          absl::StrCat("CASES = {\n    \"x\": \"model.cfg\",\n}\n", loop),
          absl::StrCat("CASES = {\n    \"x_2\": \"model.cfg\",\n}\n", loop)),
      IsEmpty());
  // Two gone for one new: which one got its name is not known.
  EXPECT_THAT(
      LostFrom(
          absl::StrCat("CASES = {\"x\": \"a.cfg\", \"y\": \"a.cfg\"}\n", loop),
          absl::StrCat("CASES = {\"z\": \"a.cfg\"}\n", loop)),
      ElementsAre("x", "y"));
  // A number does not tell which test it is.
  EXPECT_THAT(LostFrom(absl::StrCat("CASES = {\"x\": 1}\n", loop),
                       absl::StrCat("CASES = {\"z\": 1}\n", loop)),
              ElementsAre("x"));
}

TEST(WeakensRosters, ADeletedTestFileIsJudgedByItsOwnCases) {
  std::string loop = "[cc_test(name = c, srcs = [c]) for c in CASES]\n";
  std::vector<FileEdit> edits = {
      Edit("a/BUILD.bazel",
           absl::StrCat("CASES = [\"x_test.cc\", \"y_test.cc\"]\n", loop),
           absl::StrCat("CASES = [\"x_test.cc\"]\n", loop))};
  EXPECT_THAT(LostFromRosters(edits), ElementsAre("y_test.cc"));
  edits.push_back(Edit("a/y_test.cc", "TEST(Y, Y) {}\n", ""));
  EXPECT_THAT(LostFromRosters(edits), IsEmpty());
}

TEST(WeakensRosters, AMacroMakesTestsFromItsOwnListsAndItsParameters) {
  std::string macro =
      "KERNELS = [\"k1\", \"k2\"]\n\n"
      "def on_kernels(name, cases, deps):\n"
      "    for k in KERNELS:\n"
      "        for c in cases:\n"
      "            cc_test(name = name + k + c, deps = deps)\n";
  std::string fewer = absl::StrReplaceAll(macro, {{", \"k2\"", ""}});
  EXPECT_THAT(LostFromRosters({Edit("a/d.bzl", macro, fewer)}),
              ElementsAre("k2"));
  // The macro's caller gives fewer cases, and fewer deps.
  std::string call =
      "on_kernels(\n    name = \"t\",\n    cases = [\"x\", \"y\"],\n"
      "    deps = [\"p\", \"q\"],\n)\n";
  std::string less =
      "on_kernels(\n    name = \"t\",\n    cases = [\"x\"],\n"
      "    deps = [\"p\"],\n)\n";
  EXPECT_THAT(LostFromRosters({Edit("a/d.bzl", macro, macro + "# more\n"),
                               Edit("a/BUILD.bazel", call, less)}),
              ElementsAre("y"));
}

// A loop that only refuses a wrong argument makes no test: the tag that a
// matrix gives one file system's variant can go.
TEST(WeakensRosters, ALoopThatOnlyRefusesMakesNoTest) {
  std::string macro =
      "def matrix(name, kinds, tags_of):\n"
      "    for kind in tags_of:\n"
      "        if kind not in kinds:\n"
      "            fail(\n                kind,\n            )\n"
      "    for kind in kinds:\n"
      "        cc_test(name = name + kind, tags = tags_of.get(kind, []))\n";
  std::string call =
      "matrix(\n    name = \"t\",\n    kinds = [\"x\", \"y\"],\n"
      "    tags_of = {\"x\": [\"manual\"]},\n)\n";
  auto lost = [&](std::string_view from, std::string_view to) {
    return LostFromRosters(
        {Edit("a/d.bzl", macro, macro + "# more\n"),
         Edit("a/BUILD.bazel", call, absl::StrReplaceAll(call, {{from, to}}))});
  };
  EXPECT_THAT(lost("    tags_of = {\"x\": [\"manual\"]},\n", ""), IsEmpty());
  EXPECT_THAT(lost(", \"y\"", ""), ElementsAre("y"));
  // One that makes a test too is a list of tests.
  EXPECT_THAT(LostFromRosters({Edit(
                  "a/d.bzl",
                  "def m(name):\n    for k in [\"x\", \"y\"]:\n        if k "
                  "== name:\n            fail(k)\n        cc_test(name = k)\n",
                  "def m(name):\n    for k in [\"x\"]:\n        if k == name:\n"
                  "            fail(k)\n        cc_test(name = k)\n")}),
              ElementsAre("y"));
}

TEST(WeakensRosters, AListThatIsNoLongerNamedIsLostWhole) {
  std::string lists = "A = [\"x\"]\nM = [\"y\"]\n";
  // The line that goes has no string in it.
  EXPECT_THAT(
      LostFromRosters(
          {Edit("a/BUILD.bazel", absl::StrCat(lists, "CASES = A + M\n", kLoop),
                absl::StrCat(lists, "CASES = A\n", kLoop))},
          {{absl::StrCat("git diff-tree -p -U0 --no-commit-id "
                         "--no-renames --root ",
                         kLast),
            Exit(0,
                 "diff --git a/a/BUILD.bazel b/a/BUILD.bazel\n"
                 "--- a/a/BUILD.bazel\n+++ b/a/BUILD.bazel\n"
                 "@@ -3 +3 @@\n-CASES = A + M\n+CASES = A\n")}}),
      ElementsAre("y"));
  EXPECT_THAT(LostFrom(absl::StrCat(lists, "CASES = A + M\n", kLoop),
                       absl::StrCat(lists, "CASES = A\n", kLoop)),
              ElementsAre("y"));
  EXPECT_THAT(LostFrom(lists + "[cc_test(name = k) for k in A + M]\n",
                       lists + "[cc_test(name = k) for k in A]\n"),
              ElementsAre("y"));
  EXPECT_THAT(LostFrom("[cc_test(name = \"t%s\" % n) for n in [\n1,\n2,\n]]\n",
                       "[cc_test(name = \"t%s\" % n) for n in [\n1,\n]]\n"),
              ElementsAre("2"));
}

TEST(WeakensRosters, OneNewEntryIsTheMoveOrTheNewNameOfOneLostEntry) {
  std::string a = "[cc_test(name = c) for c, m in A.items()]\n";
  std::string b = "[cc_test(name = c) for c, m in B.items()]\n";
  // `z` moves to where an `x` with the same other words goes.
  EXPECT_THAT(
      LostFromRosters({Edit("a/BUILD.bazel", "A = {\"x\": \"m.cfg\"}\n" + a,
                            "A = {\"z\": \"m.cfg\"}\n" + a),
                       Edit("b/BUILD.bazel", "B = {\"z\": \"n.cfg\"}\n" + b,
                            "B = {}\n" + b)}),
      ElementsAre("x"));
}

TEST(WeakensRosters, WordsThatOthersHaveTooTellNoNewName) {
  for (std::string_view word : {"True", "False", "None", "3"}) {
    EXPECT_THAT(
        LostFrom(absl::StrCat("CASES = [(\"y\", ", word, ")]\n", kLoop),
                 absl::StrCat("CASES = [(\"z\", ", word, ")]\n", kLoop)),
        ElementsAre("y"))
        << word;
  }
  // They changed too, or two new entries have them.
  std::string y = absl::StrCat("CASES = [(\"y\", \"m\")]\n", kLoop);
  EXPECT_THAT(LostFrom(y, absl::StrCat("CASES = [(\"z\", \"n\")]\n", kLoop)),
              ElementsAre("y"));
  EXPECT_THAT(
      LostFrom(
          y, absl::StrCat("CASES = [(\"z\", \"m\"), (\"w\", \"m\")]\n", kLoop)),
      ElementsAre("y"));
  // Another entry of the list has them.
  EXPECT_THAT(
      LostFrom(absl::StrCat("CASES = [(\"x\", \"long\"), (\"y\", \"long\")]\n",
                            kLoop),
               absl::StrCat("CASES = [(\"x\", \"long\"), (\"z\", \"long\")]\n",
                            kLoop)),
      ElementsAre("y"));
}

TEST(WeakensRosters, ADeletedFileWithNoCasesDoesNotFreeItsEntry) {
  std::string loop = "[sh_test(name = c, srcs = [c]) for c in CASES]\n";
  std::vector<FileEdit> edits = {
      Edit("a/BUILD.bazel",
           absl::StrCat("CASES = [\"x_test.sh\", \"y_test.sh\"]\n", loop),
           absl::StrCat("CASES = [\"x_test.sh\"]\n", loop)),
      Edit("a/y_test.sh", "set -e\ndiff a b\n", "")};
  EXPECT_THAT(LostFromRosters(edits), ElementsAre("y_test.sh"));
}

TEST(WeakensRosters, TheDefaultOfAMacrosParameterIsAList) {
  std::string macro =
      "def on(name, kinds = [\"x\", \"y\"]):\n"
      "    for k in kinds:\n"
      "        cc_test(name = name + k)\n";
  EXPECT_THAT(
      LostFromRosters({Edit("a/d.bzl", macro,
                            absl::StrReplaceAll(macro, {{", \"y\"", ""}}))}),
      ElementsAre("y"));
}

// The answers of git when b/BUILD.bazel, with the text `user`, is what the
// search for CASES finds, or when the search ends with another `found`.
absl::flat_hash_map<std::string, CommandResult> UserAnswers(
    const CommandResult &found, std::string_view user) {
  absl::flat_hash_map<std::string, CommandResult> answers;
  for (const std::string &revision :
       {absl::StrCat(kLast, "^"), std::string(kLast)}) {
    CommandResult at = found;
    if (at.exit_code == 0) {
      at.output = absl::StrCat(revision, ":b/BUILD.bazel\n");
    }
    answers[absl::StrCat("git grep -l -w -F -e CASES ", revision,
                         " -- *BUILD.bazel *.bzl")] = at;
    answers[absl::StrCat("git show ", revision, ":b/BUILD.bazel")] =
        Exit(0, std::string(user));
  }
  return answers;
}

constexpr char kUser[] =
    "load(\"//a:cases.bzl\", \"OTHER\", C = \"CASES\")\n"
    "[cc_test(name = c) for c in C + OTHER]\n";

TEST(WeakensRosters, AConstantOfABzlFileIsJudgedByWhoLoadsIt) {
  std::vector<FileEdit> edits = {
      Edit("a/cases.bzl", "CASES = [\"x\", \"y\"]\n", "CASES = [\"x\"]\n")};
  EXPECT_THAT(LostFromRosters(edits, UserAnswers(Exit(0), kUser)),
              ElementsAre("y"));
  EXPECT_THAT(
      LostFromRosters(edits, UserAnswers(Exit(0),
                                         "load(\"//a:cases.bzl\", \"CASES\")\n"
                                         "filegroup(srcs = CASES)\n")),
      IsEmpty());
  // Nobody names it.
  EXPECT_THAT(LostFromRosters(edits, UserAnswers(Exit(1), "")), IsEmpty());
  // The whole constant goes.
  EXPECT_THAT(
      LostFromRosters({Edit("a/cases.bzl", "CASES = [\"x\"]\n", "f()\n")},
                      UserAnswers(Exit(0), kUser)),
      ElementsAre("x"));
}

TEST(WeakensRosters, AGitThatFailsIsNoVerdict) {
  std::vector<FileEdit> edits = {
      Edit("a/cases.bzl", "CASES = [\"x\", \"y\"]\n", "CASES = [\"x\"]\n")};
  absl::flat_hash_map<std::string, CommandResult> answers =
      UserAnswers(Exit(0), kUser);
  std::vector<std::string> commands = {
      absl::StrCat("git ls-tree -r --name-only ", kLast),
      ShowBase("a/cases.bzl")};
  for (const auto &[command, answer] : answers) commands.push_back(command);
  for (const std::string &command : commands) {
    absl::flat_hash_map<std::string, CommandResult> broken = answers;
    broken[command] = Exit(kFatal, "fatal: broken\n");
    EXPECT_THAT(LostFromRosters(edits, broken),
                ElementsAre(HasSubstr("broken")))
        << command;
  }
  // The search itself does not run.
  ScriptedRunner runner = EditCommit(edits);
  runner
      .answers[absl::StrCat("git diff-tree -p -U0 --no-commit-id "
                            "--no-renames --root ",
                            kLast)] = Exit(0, WholeDiff(edits));
  runner.answers[absl::StrCat("git ls-tree -r --name-only ", kLast)] =
      Exit(0, "a/cases.bzl\n");
  EXPECT_THAT(CheckWeakens(runner, MakeOptions()),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("git grep")));
}

TEST(WeakensRosters, AFileThatIsNoTestAndNoStarlarkIsNotRead) {
  ScriptedRunner runner = TwoCommits(
      WholeDiff({Edit("a/x.cc", "f(\"x\");\n", "f();\n")}), "1.1: change\n");
  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));
  EXPECT_THAT(report.commits, IsEmpty());
}

TEST(WeakensRosters, TheFormsOfAListAreRead) {
  auto names = [](std::string_view text) {
    std::vector<std::string> entries;
    for (const RosterEntry &entry :
         RostersOf(text, {.macros = {"proof"},
                          .parameters = {"_on.cases"},
                          .constants = {"USED"}})
             .entries) {
      entries.push_back(entry.name);
    }
    return entries;
  };
  // Loops of a macro that `macros` lists, and with a condition.
  EXPECT_THAT(names("[proof(name = c) for c in ['x'] if c]\n"),
              ElementsAre("x"));
  EXPECT_THAT(names("[native.sh_test(name = c) for (c, d) in ['x']]\n"),
              ElementsAre("x"));
  // Two strings in an entry, an entry with none, and a long string.
  EXPECT_THAT(names("USED = [('x', 'y'), 3, NAME, \"\"\"z\"\"\"]\n"),
              ElementsAre("x", "3", "NAME", "z"));
  // Groups, calls with a keyword, indexes and methods.
  EXPECT_THAT(names("USED = (['x'] + dict(k = ['y']) + f(['z']))\n"),
              ElementsAre("x", "y", "z"));
  EXPECT_THAT(names("OTHER = {'k': ['x']}\nUSED = OTHER['k'].copy()\n"),
              ElementsAre("k"));
  EXPECT_THAT(names("USED = USED + ['x']\n"), ElementsAre("x"));
  EXPECT_THAT(names("USED = [f(x) for x in ['x', 'y']]\n"),
              ElementsAre("x", "y"));
  // Names that start with `_`, and a macro called with a parameter by place.
  EXPECT_THAT(names("_C = ['x']\n_on(C, cases = _C)\n"), ElementsAre("x"));
  // A `data` that is a call with a list in it is judged by its lines.
  EXPECT_THAT(names("proof(data = glob(['x']))\n"), IsEmpty());
  // Text that no Starlark reads makes no crash.
  for (std::string_view text :
       {"  x = 1", "def", "def f", "load", "load(", "[proof(x) for",
        "USED =", "[proof(x) for c in", "USED = [", "USED = [\"", "USED = [,]",
        ")", "", "[proof(x) for c]", "def f(x):\n  proof(", "x"}) {
    EXPECT_THAT(names(text).size(), ::testing::Le(1u)) << text;
  }
}

// The first line of a commit message's entry has room for few words.
TEST(Weakens, AReasonMayStartOnTheLineBelow) {
  std::vector<FileEdit> edits = {Edit("a/x_test.cc",
                                      "TEST(A, B) {\n  EXPECT_EQ(a, 1);\n}\n",
                                      "TEST(A, B) {\n}\n")};
  ASSERT_OK_AND_ASSIGN(WeakensReport waived,
                       CheckWhole(edits, "1.1: c\n\nWeakens:\n  a is gone\n"));
  ASSERT_OK_AND_ASSIGN(WeakensReport empty,
                       CheckWhole(edits, "1.1: c\n\nWeakens:\n"));

  EXPECT_TRUE(waived.Accepted());
  EXPECT_FALSE(empty.Accepted());
}

TEST(WeakensRosters, AnEntryThatTheRangeAddedItselfIsFree) {
  std::vector<FileEdit> edits = {
      Edit("a/BUILD.bazel", absl::StrCat("CASES = [\"x\", \"y\"]\n", kLoop),
           absl::StrCat("CASES = [\"x\"]\n", kLoop))};
  EXPECT_THAT(LostFromRosters(
                  edits, {{ShowBase("a/BUILD.bazel"),
                           Exit(0, absl::StrCat("CASES = [\"x\"]\n", kLoop))}}),
              IsEmpty());
}

TEST(WeakensRosters, TheReportSaysWhatWasLostAndAReasonThatNamesItWaives) {
  std::vector<FileEdit> edits = {
      Edit("a/BUILD.bazel",
           absl::StrCat("CASES = [\n    \"x\",\n    \"y\",\n]\n", kLoop),
           absl::StrCat("CASES = [\n    \"x\",\n]\n", kLoop))};
  ASSERT_OK_AND_ASSIGN(WeakensReport silent, CheckWhole(edits));
  ASSERT_OK_AND_ASSIGN(WeakensReport waived,
                       CheckWhole(edits, "1.1: c\n\nWeakens: x covers y\n"));

  EXPECT_FALSE(silent.Accepted());
  EXPECT_THAT(FormatWeakensReport(silent),
              HasSubstr("  lost from a list that tests are made from: y at "
                        "a/BUILD.bazel:3\n    - \"y\"\n"));
  EXPECT_TRUE(waived.Accepted());
}

// ---- The checks of the proofs by crux --------------------------------------

constexpr char kHarness[] =
    "inline void Check(bool condition, const char *what) {\n"
    "  CrucibleAssert(condition, what);\n"
    "}\n"
    "\n"
    "void Prove() {\n"
    "  Check(taken == 1, \"base\");\n"
    "  if (taken) {\n"
    "    CheckRow(piece != 0,\n"
    "             \"empty\");\n"
    "  }\n"
    "  check(taken, \"end\");\n"
    "  Reached();\n"
    "}\n";

// What a commit that puts `to` for `from` in kHarness, the file `path`, is
// told, or the error of the check.
std::vector<std::string> HarnessFindings(
    std::string_view from, std::string_view to,
    std::string_view path = "tools/parser_proof/proof_only/harness_x.cc") {
  absl::StatusOr<WeakensReport> report =
      CheckWhole({Edit(std::string(path), kHarness,
                       absl::StrReplaceAll(kHarness, {{from, to}}))});
  if (!report.ok()) return {report.status().ToString()};
  std::vector<std::string> told;
  for (const WeakensCommit &commit : report->commits) {
    for (const WeakensFinding &finding : commit.findings) {
      told.push_back(finding.kind == WeakensFindingKind::kRemovedAssertion
                         ? absl::StrCat("removed in ", finding.name)
                         : absl::StrCat("changed to ", finding.new_text));
    }
  }
  return told;
}

TEST(WeakensProofs, ACheckThatIsGoneOrChecksLessIsAFinding) {
  for (std::string_view gone :
       {"  Check(taken == 1, \"base\");\n", "  check(taken, \"end\");\n",
        "    CheckRow(piece != 0,\n             \"empty\");\n",
        "  CrucibleAssert(condition, what);\n"}) {
    EXPECT_THAT(HarnessFindings(gone, ""),
                ElementsAre(HasSubstr("removed in ")))
        << gone;
  }
  EXPECT_THAT(HarnessFindings("taken == 1", "x || taken == 1"),
              ElementsAre("changed to   Check(x || taken == 1, \"base\");"));
  EXPECT_THAT(HarnessFindings("CrucibleAssert(", "crucible_assert("),
              ElementsAre("changed to   crucible_assert(condition, what);"));
}

TEST(WeakensProofs, WhatAStandInRequiresOfItsCallerIsACheck) {
  EXPECT_THAT(
      StatementReport("tools/kernel_proof/credential_calls.cc",
                      "void F() {\n  Require(count == 1, \"one\");\n}\n",
                      "void F() {\n}\n"),
      HasSubstr("removed assertion"));
}

TEST(WeakensProofs, WhatChecksAsMuchIsFree) {
  EXPECT_THAT(
      HarnessFindings("  Reached();", "  Check(a, \"b\");\n  Reached();"),
      IsEmpty());
  EXPECT_THAT(HarnessFindings("CheckRow(piece != 0,\n             \"empty\")",
                              "CheckRow(piece != 0, \"empty\")"),
              IsEmpty());
  // The function that checks is no check itself.
  EXPECT_THAT(HarnessFindings("bool condition", "bool holds, bool condition"),
              IsEmpty());
}

TEST(WeakensProofs, OnlyTheFilesOfAProofHaveThem) {
  std::string_view gone = "  Check(taken == 1, \"base\");\n";
  for (std::string_view path :
       {"tools/parser_proof/x_ghost.h", "tools/kernel_proof/harness_x.cc",
        "tools/sqlite_proof/proof_only/heap.cc", "bedrock/proof/crucible.h"}) {
    EXPECT_THAT(HarnessFindings(gone, "", path), SizeIs(1)) << path;
  }
  for (std::string_view path :
       {"tools/parser_proof/x_text.cc", "tools/parser_proof/proofs.bzl",
        "tools/x.h", "dcfs/x_test.cc"}) {
    EXPECT_THAT(HarnessFindings(gone, "", path), IsEmpty()) << path;
  }
}

}  // namespace
}  // namespace dcfs
