// SPDX-License-Identifier: MIT
// Unit tests of the test-weakening check (tools/weakens.h) over a scripted
// runner: no git is run.
#include "tools/weakens.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_join.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_first.h"

namespace dcfs::weakens {
namespace {

using ::absl_testing::StatusIs;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

// The two commits of the scripted slice: the first (kFirst) is the slice's
// base commit, the last (kLast) the one under test.
constexpr char kFirst[] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
constexpr char kLast[] = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";

test_first::CommandResult Exit(int exit_code, std::string output = "") {
  return {.exit_code = exit_code, .output = std::move(output)};
}

// A runner that answers the scripted command lines (the argv joined with
// spaces) and makes every other command an internal error, so a command the
// check did not expect is a test failure and not a silent pass.
class ScriptedRunner : public test_first::CommandRunner {
 public:
  absl::StatusOr<test_first::CommandResult> Run(
      std::span<const std::string> argv) override {
    std::string line = absl::StrJoin(argv, " ");
    if (auto at = answers.find(line); at != answers.end()) return at->second;
    return absl::InternalError("unscripted command: " + line);
  }

  absl::flat_hash_map<std::string, test_first::CommandResult> answers;
};

// The options of a check of kFirst..kLast.
Options MakeOptions() { return {.first = kFirst, .last = kLast}; }

// The scripted answers for a slice whose first commit changes nothing and
// whose last commit is `diff` with the message `message`.
ScriptedRunner TwoCommits(std::string diff, std::string message) {
  ScriptedRunner r;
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

  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, MakeOptions()));

  EXPECT_FALSE(report.Accepted());
  ASSERT_EQ(report.commits.size(), 1);
  const Commit &commit = report.commits[0];
  EXPECT_EQ(commit.id, kLast);
  ASSERT_EQ(commit.findings.size(), 1);
  const Finding &finding = commit.findings[0];
  EXPECT_EQ(finding.kind, FindingKind::kDeletedTest);
  EXPECT_EQ(finding.name, "FooTest.Works");
  EXPECT_EQ(finding.file, "dcfs/foo_test.cc");
  EXPECT_EQ(finding.line, 1);
  EXPECT_EQ(finding.old_text, "TEST_F(FooTest, Works) {");
  EXPECT_THAT(finding.new_text, IsEmpty());
}

TEST(Weakens, AChangedExpectedValueIsAFinding) {
  std::string diff =
      "diff --git a/dcfs/foo_test.cc b/dcfs/foo_test.cc\n"
      "index 1234567..89abcde\n"
      "--- a/dcfs/foo_test.cc\n"
      "+++ b/dcfs/foo_test.cc\n"
      "@@ -10,1 +10,1 @@\n"
      "-  EXPECT_EQ(count, 42);\n"
      "+  EXPECT_EQ(count, 43);\n";
  ScriptedRunner runner = TwoCommits(diff, "1.1: change the expectation\n");

  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, MakeOptions()));

  EXPECT_FALSE(report.Accepted());
  ASSERT_EQ(report.commits.size(), 1);
  ASSERT_EQ(report.commits[0].findings.size(), 1);
  const Finding &finding = report.commits[0].findings[0];
  EXPECT_EQ(finding.kind, FindingKind::kChangedValue);
  EXPECT_THAT(finding.name, IsEmpty());
  EXPECT_EQ(finding.file, "dcfs/foo_test.cc");
  EXPECT_EQ(finding.line, 10);
  EXPECT_EQ(finding.old_text, "  EXPECT_EQ(count, 42);");
  EXPECT_EQ(finding.new_text, "  EXPECT_EQ(count, 43);");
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

  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, MakeOptions()));

  EXPECT_FALSE(report.Accepted());
  ASSERT_EQ(report.commits.size(), 1);
  ASSERT_EQ(report.commits[0].findings.size(), 1);
  const Finding &finding = report.commits[0].findings[0];
  EXPECT_EQ(finding.kind, FindingKind::kChangedValue);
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

  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, MakeOptions()));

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

  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, MakeOptions()));

  EXPECT_FALSE(report.Accepted());
  ASSERT_EQ(report.commits.size(), 1);
  ASSERT_EQ(report.commits[0].findings.size(), 1);
  const Finding &finding = report.commits[0].findings[0];
  EXPECT_EQ(finding.kind, FindingKind::kDeletedTest);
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

  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, MakeOptions()));

  EXPECT_FALSE(report.Accepted());
  ASSERT_EQ(report.commits.size(), 1);
  ASSERT_EQ(report.commits[0].findings.size(), 1);
  const Finding &finding = report.commits[0].findings[0];
  EXPECT_EQ(finding.kind, FindingKind::kDeletedTest);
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

  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, MakeOptions()));

  EXPECT_TRUE(report.Accepted());
  ASSERT_EQ(report.commits.size(), 1);
  EXPECT_EQ(report.commits[0].waiver, "the syscall it exercised is gone");
}

TEST(Weakens, AnEmptyWeakensTrailerIsNotAWaiver) {
  std::string message = "1.1: delete the test\n\nWeakens:\n";
  ScriptedRunner runner = TwoCommits(kDeletedFileDiff, message);

  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, MakeOptions()));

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

  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, MakeOptions()));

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

  ASSERT_OK_AND_ASSIGN(Report report, Check(runner, MakeOptions()));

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
  EXPECT_EQ(Normalize("EXPECT_EQ(a, 42)"), Normalize("EXPECT_EQ(a, 43)"));
  // A changed operator (the macro).
  EXPECT_EQ(Normalize("EXPECT_EQ(a, 42)"), Normalize("EXPECT_NE(a, 43)"));
  // A changed string literal.
  EXPECT_EQ(Normalize("EXPECT_EQ(s, \"x\")"), Normalize("EXPECT_EQ(s, \"y\")"));
  // A changed Python assertion value.
  EXPECT_EQ(Normalize("self.assertEqual(a, 42)"),
            Normalize("self.assertEqual(a, 43)"));
  // A changed Python assert method (the operator).
  EXPECT_EQ(Normalize("self.assertEqual(a, 42)"),
            Normalize("self.assertNotEqual(a, 43)"));
  // A name that starts `assert` but is not an assert method stays whole.
  EXPECT_NE(Normalize("assertion(a, 42)"), Normalize("assertEqual(a, 42)"));
  // Different identifiers are not the same assertion.
  EXPECT_NE(Normalize("EXPECT_EQ(a, 42)"), Normalize("EXPECT_EQ(b, 42)"));
}

TEST(Weakens, WaiverReadsTheWeakensTrailer) {
  // A trailer in the last paragraph.
  EXPECT_EQ(Waiver("subject\n\nbody\n\nWeakens: a reason\n"), "a reason");
  // No trailer.
  EXPECT_EQ(Waiver("subject\n\nbody\n"), std::nullopt);
  // An empty reason.
  EXPECT_EQ(Waiver("subject\n\nWeakens:\n"), std::nullopt);
  // A paragraph after the trailer.
  EXPECT_FALSE(
      Waiver("subject\n\nWeakens: a reason\n\ntrailing\n").has_value());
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
  ASSERT_OK_AND_ASSIGN(std::vector<FileDiff> files, ParseDiff(diff));
  ASSERT_EQ(files.size(), 1);
  EXPECT_EQ(files[0].path, "dcfs/foo_test.cc");
  ASSERT_EQ(files[0].hunks.size(), 1);
  const Hunk &hunk = files[0].hunks[0];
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
  ASSERT_OK_AND_ASSIGN(std::vector<FileDiff> files, ParseDiff(diff));
  ASSERT_EQ(files.size(), 2);
  EXPECT_EQ(files[0].path, "dcfs/gone.cc");
  EXPECT_EQ(files[1].path, "dcfs/new.cc");
}

TEST(Weakens, FormatReportNamesTheFindings) {
  Report report;
  report.first = kFirst;
  report.last = kLast;
  Commit commit;
  commit.id = kLast;
  commit.findings.push_back({.kind = FindingKind::kDeletedTest,
                             .name = "FooTest.Works",
                             .file = "dcfs/foo_test.cc",
                             .line = 1,
                             .old_text = "TEST_F(FooTest, Works) {",
                             .new_text = ""});
  report.commits.push_back(std::move(commit));

  std::string text = FormatReport(report);
  EXPECT_THAT(text, HasSubstr("weakens: REJECTED"));
  EXPECT_THAT(text, HasSubstr("slice: aaaaaaaaaaaa..bbbbbbbbbbbb"));
  EXPECT_THAT(text, HasSubstr("commit bbbbbbbbbbbb:"));
  EXPECT_THAT(text, HasSubstr("deleted test case: FooTest.Works at "
                              "dcfs/foo_test.cc:1"));
  EXPECT_THAT(text, HasSubstr("- TEST_F(FooTest, Works) {"));
}

TEST(Weakens, FormatReportShowsAChangedValueAndAWaiver) {
  Report report;
  report.first = kFirst;
  report.last = kLast;
  Commit commit;
  commit.id = kLast;
  commit.findings.push_back({.kind = FindingKind::kChangedValue,
                             .name = "",
                             .file = "dcfs/foo_test.cc",
                             .line = 7,
                             .old_text = "EXPECT_EQ(a, 42);",
                             .new_text = "EXPECT_EQ(a, 43);"});
  commit.waiver = "the value moved";
  report.commits.push_back(std::move(commit));

  std::string text = FormatReport(report);
  EXPECT_THAT(text, HasSubstr("weakens: ACCEPTED"));
  EXPECT_THAT(text, HasSubstr("changed expected value at dcfs/foo_test.cc:7"));
  EXPECT_THAT(text, HasSubstr("- EXPECT_EQ(a, 42);"));
  EXPECT_THAT(text, HasSubstr("+ EXPECT_EQ(a, 43);"));
  EXPECT_THAT(text, HasSubstr("Weakens: the value moved"));
}

TEST(Weakens, ACommitWithoutFindingsIsAccepted) {
  EXPECT_TRUE(Commit{}.Accepted());
}

TEST(Weakens, AFailingGitLogIsAnError) {
  ScriptedRunner runner = TwoCommits(kDeletedFileDiff, "");
  runner.answers.erase(std::string("git log -1 --format=%B ") + kLast);
  EXPECT_THAT(
      Check(runner, MakeOptions()),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("unscripted command")));
}

TEST(Weakens, AnUnscriptedCommandIsAnError) {
  ScriptedRunner runner;  // nothing scripted
  EXPECT_THAT(
      Check(runner, MakeOptions()),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("unscripted command")));
}

TEST(Weakens, AnEmptyFirstIsAnError) {
  ScriptedRunner runner;
  Options options = {.first = "", .last = kLast};
  EXPECT_THAT(Check(runner, options),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

}  // namespace
}  // namespace dcfs::weakens
