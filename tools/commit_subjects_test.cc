// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of //tools:commit_subjects (COMMIT_SUBJECTS): canned
// subjects and messages, one accepted and one rejected per rule that is left.
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

namespace fs = std::filesystem;

using ::absl_testing::IsOk;
using ::testing::HasSubstr;
using ::testing::Not;

// A string of N ASCII letters: N columns.
std::string Filler(size_t n) {
  std::string filler(n, 'x');
  return filler;
}

// The longest subject or body line (docs/style.md 7), and the lines the check
// lets run longer: one with a URL and an indented code block.
constexpr size_t kMaxColumns = 72;
constexpr size_t kUrlColumns = 80;
constexpr size_t kCodeColumns = 90;
constexpr std::string_view kPrefix = "26.13: ";
// With "Reported-By: " before it, a trailer value over the width.
constexpr size_t kReportedByColumns = 61;

constexpr std::string_view kNoCoAuthor = "Co-Authored-By: N/A";
constexpr std::string_view kClaude =
    "Co-Authored-By: Claude Haiku 5.5 <noreply@anthropic.com>";
constexpr std::string_view kSession =
    "Claude-Session: https://claude.ai/code/session_x";

class CommitSubjectsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    script_ = ScriptPathFromEnv("COMMIT_SUBJECTS");
    ASSERT_OK_AND_ASSIGN(work_, ScriptNewDirectory("work"));
  }

  // The script with `mode` over `input`, its output and errors together.
  ScriptOutcome RunOver(
      std::string_view mode, std::string_view input,
      std::vector<std::pair<std::string, std::string>> env = {}) {
    std::string path = absl::StrCat(work_, "/input");
    EXPECT_THAT(ScriptWriteFile(path, input), IsOk());
    absl::StatusOr<ScriptOutcome> run = RunScript(
        script_, {std::string(mode)}, {.stdin_file = path, .environment = env});
    EXPECT_THAT(run, IsOk());
    return *run;
  }

  void Accepts(std::string_view subject) {
    ScriptOutcome run = RunOver("--stdin", absl::StrCat(subject, "\n"));
    EXPECT_EQ(run.exit_code, 0)
        << "rejected a good subject: " << subject << "\n"
        << run.output;
  }

  void Rejects(std::string_view subject) {
    ScriptOutcome run = RunOver("--stdin", absl::StrCat(subject, "\n"));
    EXPECT_NE(run.exit_code, 0) << "accepted a bad subject: " << subject;
    EXPECT_THAT(run.output, HasSubstr(subject))
        << "the failure does not name the subject";
  }

  // `HASH<TAB>SUBJECT`, a newline and the body, NUL-terminated (as
  // `git log -z --format='%h%x09%B'`).
  static std::string Message(std::string_view subject, std::string_view body) {
    return absl::StrCat("abc1234\t", subject, "\n", body, "\n",
                        std::string(1, '\0'));
  }

  void AcceptsMessage(
      std::string_view subject, std::string_view body,
      std::vector<std::pair<std::string, std::string>> env = {}) {
    ScriptOutcome run =
        RunOver("--stdin-messages", Message(subject, body), std::move(env));
    EXPECT_EQ(run.exit_code, 0)
        << "rejected a good message: " << subject << "\n"
        << run.output;
  }

  void RejectsMessage(
      std::string_view subject, std::string_view body, std::string_view reason,
      std::vector<std::pair<std::string, std::string>> env = {}) {
    ScriptOutcome run =
        RunOver("--stdin-messages", Message(subject, body), std::move(env));
    EXPECT_NE(run.exit_code, 0) << "accepted a bad message: " << subject;
    EXPECT_THAT(run.output, HasSubstr(reason))
        << "wrong failure for " << subject;
  }

  std::string script_;
  std::string work_;
};

// No argument, or three of which the first is not `--workspace=DIR`, is a
// usage error (2), not a range.
TEST_F(CommitSubjectsTest, AWrongNumberOfArgumentsIsAUsageError) {
  for (const std::vector<std::string> &args :
       {std::vector<std::string>{}, std::vector<std::string>{"a", "b"},
        std::vector<std::string>{"--workspace=x", "a", "b"}}) {
    absl::StatusOr<ScriptOutcome> run = RunScript(script_, args);
    ASSERT_THAT(run, IsOk());
    EXPECT_EQ(run->exit_code, 2) << absl::StrJoin(args, " ");
    EXPECT_THAT(run->output, HasSubstr("usage: commit_subjects"));
  }
}

// The commit-msg hook's mode: the message checks, then the tools of the
// history gate (none is installed where this runs, so they are named).
TEST_F(CommitSubjectsTest, TheHookModeRefusesABadMessage) {
  ScriptOutcome run =
      RunOver("--commit-msg", Message(Filler(kMaxColumns + 1), "Body."));
  EXPECT_NE(run.exit_code, 0);
  EXPECT_THAT(run.output, HasSubstr("subject is 73 columns"));
}

TEST_F(CommitSubjectsTest, TheHookModeLetsAGoodMessageThroughWithAWarning) {
  ScriptOutcome run =
      RunOver("--commit-msg",
              Message("25.1: s", absl::StrCat("\nBody.\n\n", kNoCoAuthor)));
  EXPECT_EQ(run.exit_code, 0) << run.output;
  EXPECT_THAT(run.output, HasSubstr("bazel run //tools:install_hooks"));
}

TEST_F(CommitSubjectsTest, ASubjectIsAtMost72Columns) {
  Accepts(Filler(kMaxColumns));
  Accepts("Fix the thing");
  Rejects(Filler(kMaxColumns + 1));
}

// An empty range (no commits) passes.
TEST_F(CommitSubjectsTest, NoSubjectsPass) {
  EXPECT_EQ(RunOver("--stdin", "").exit_code, 0);
}

// A list with one bad subject among good ones fails and names only it.
TEST_F(CommitSubjectsTest, AMixedListNamesOnlyTheBadSubject) {
  ScriptOutcome run = RunOver(
      "--stdin",
      absl::StrCat("26.8: fine\n", Filler(kMaxColumns + 1), "\nplan: fine\n"));
  EXPECT_NE(run.exit_code, 0) << "a mixed list passed";
  EXPECT_THAT(run.output,
              HasSubstr(absl::StrCat(" ", Filler(kMaxColumns + 1))));
  EXPECT_THAT(run.output, Not(HasSubstr("26.8")));
}

// --stdin-log carries a hash per subject, and the failure names the hash of
// the offending commit and only that one.
TEST_F(CommitSubjectsTest, ALogNamesTheHashOfTheBadCommitOnly) {
  ScriptOutcome run =
      RunOver("--stdin-log",
              absl::StrCat("abc1234\t26.8: fine\ndef5678\t",
                           Filler(kMaxColumns + 1), "\n0a1b2c3\tplan: fine\n"));
  EXPECT_NE(run.exit_code, 0) << "a bad subject in a log passed";
  EXPECT_THAT(run.output, HasSubstr("def5678"));
  EXPECT_THAT(run.output, HasSubstr(Filler(kMaxColumns + 1)));
  EXPECT_THAT(run.output, Not(HasSubstr("abc1234")));
  EXPECT_THAT(run.output, Not(HasSubstr("0a1b2c3")));
  EXPECT_EQ(RunOver("--stdin-log", "abc1234\t26.8: fine\n").exit_code, 0);
}

// A 72-column subject passes, a 73-column one fails and is named.
TEST_F(CommitSubjectsTest, AMessagesSubjectIsAtMost72Columns) {
  std::string trailer = absl::StrCat("Plain body.\n\n", kNoCoAuthor);
  AcceptsMessage(absl::StrCat(kPrefix, Filler(kMaxColumns - kPrefix.size())),
                 trailer);
  RejectsMessage(
      absl::StrCat(kPrefix, Filler(kMaxColumns - kPrefix.size() + 1)), trailer,
      absl::StrCat("subject is 73 columns (max 72): abc1234 26.13: ",
                   Filler(kMaxColumns - kPrefix.size() + 1),
                   "; fix: shorten the subject to at most 72 columns; see "
                   "docs/rules/style/commit-subject.md\n"));
}

// A 73-column body line fails and is named by its number; the same width is
// fine at 72.
TEST_F(CommitSubjectsTest, ABodyLineIsAtMost72Columns) {
  AcceptsMessage(
      "26.13: short",
      absl::StrCat("Para one.\n", Filler(kMaxColumns), "\n\n", kNoCoAuthor));
  RejectsMessage(
      "26.13: short",
      absl::StrCat("Para one.\n", Filler(kMaxColumns + 1), "\n\n", kNoCoAuthor),
      absl::StrCat("body line 2 is 73 columns (max 72): abc1234 ",
                   Filler(kMaxColumns + 1),
                   "; fix: wrap the line at 72 columns, or indent it if it "
                   "quotes a capture byte for byte; see "
                   "docs/rules/style/commit-body.md\n"));
}

// Exempt body lines: a URL, a quote, an indented block, a tab block.
TEST_F(CommitSubjectsTest, SomeLongBodyLinesAreExempt) {
  AcceptsMessage(
      "26.13: short",
      absl::StrCat("See https://example.com/", Filler(kUrlColumns),
                   " for it.\n> quoted ", Filler(kUrlColumns),
                   "\nExample:\n\n    ", Filler(kCodeColumns), "\n\t",
                   Filler(kCodeColumns), "\n\n", kNoCoAuthor));
}

// A known trailer key that starts a line outside the final trailer block is
// refused, naming the key: the gate reads these keys from the last paragraph
// only (git interpret-trailers --parse), so one elsewhere would be ignored.
TEST_F(CommitSubjectsTest, AKnownKeyOutsideTheFinalTrailerBlockIsRefused) {
  for (std::string_view key :
       {"Weakens", "Russ-approved", "Local-tests-deferred"}) {
    RejectsMessage(
        "26.13: short",
        absl::StrCat("Did the work.\n\n", key, ": a value\n\nMore text.\n\n",
                     kNoCoAuthor),
        absl::StrCat("trailer ", key,
                     ": starts a line outside the final trailer block: "
                     "abc1234 26.13: short; fix: move the `",
                     key,
                     ":` line into the last paragraph; see "
                     "docs/rules/style/commit-body.md\n"));
    AcceptsMessage("26.13: short",
                   absl::StrCat("Did the work.\n\nMore text.\n\n", key,
                                ": a value\n", kNoCoAuthor));
  }
}

// git accepts a space before the colon, `Key : value`: a stray one is
// refused, and a stray `Key: v` is not hidden by one in the final block.
TEST_F(CommitSubjectsTest, ASpaceBeforeTheColonDoesNotHideAKey) {
  RejectsMessage(
      "26.13: short",
      absl::StrCat("Did the work.\n\nWeakens : a value\n\n", kNoCoAuthor),
      "trailer Weakens: starts a line outside the final trailer block");
  RejectsMessage("26.13: short",
                 absl::StrCat("Did the work.\n\nRuss-approved: a\n\nMore "
                              "text.\n\nRuss-approved : b\n",
                              kNoCoAuthor),
                 "trailer Russ-approved: starts a line outside the final "
                 "trailer block");
  AcceptsMessage("26.13: short",
                 absl::StrCat("Did the work.\n\nMore text.\n\nWeakens : a "
                              "value\n",
                              kNoCoAuthor));
}

// Case does not matter to git, so it does not to the check.
TEST_F(CommitSubjectsTest, CaseOfAKeyDoesNotMatter) {
  RejectsMessage(
      "26.13: short",
      absl::StrCat("Did the work.\n\nweakens: a value\n\n", kNoCoAuthor),
      "starts a line outside the final trailer block");
}

// Co-Authored-By is one of the keys.
TEST_F(CommitSubjectsTest, CoAuthoredByIsOneOfTheKeys) {
  RejectsMessage("26.13: short",
                 absl::StrCat("Did the work.\n\n", kClaude,
                              "\n\nReviewed-By: someone\n", kNoCoAuthor),
                 "trailer Co-Authored-By: starts a line outside the final "
                 "trailer block");
}

// A key inside a line, or an indented one, is prose.
TEST_F(CommitSubjectsTest, AKeyInsideALineOrIndentedIsProse) {
  AcceptsMessage("26.13: short",
                 absl::StrCat("Names the Weakens: trailer mid-line, and\n"
                              "  Russ-approved: a indented.\n\n",
                              kNoCoAuthor));
}

// A missing Co-Authored-By trailer fails on an agent commit (a Claude-Session
// line or an agents: subject) and is fine once the trailer is there.
TEST_F(CommitSubjectsTest, AMissingCoAuthorTrailerFailsOnAnAgentCommit) {
  RejectsMessage(
      "26.13: short", absl::StrCat("Did the work.\n\n", kSession),
      "missing Co-Authored-By trailer in the final trailer block: abc1234 "
      "26.13: short; fix: name the model that wrote the commit, as "
      "`Co-Authored-By: Name <address>`; `Co-Authored-By: N/A` only "
      "if none did; see docs/rules/style/commit-body.md\n");
  AcceptsMessage("26.13: short",
                 absl::StrCat("Did the work.\n\n", kClaude, "\n", kSession));
}

// Other trailers may share the final block, before or after Co-Authored-By.
TEST_F(CommitSubjectsTest, OtherTrailersMayShareTheFinalBlock) {
  AcceptsMessage(
      "26.13: short",
      absl::StrCat("Did the work.\n\nReported-By: Hamming\n", kClaude,
                   "\nReviewed-By: claude-opus-5-5 (dcfs-reviewer, MERGE)\n",
                   kSession));
}

// The Co-Authored-By trailer is in the final trailer block: one in an earlier
// paragraph does not count.
TEST_F(CommitSubjectsTest, ACoAuthorInAnEarlierParagraphDoesNotCount) {
  RejectsMessage("26.13: short",
                 absl::StrCat("Did the work.\n\n", kClaude,
                              "\n\nMore text after it.\n\n", kSession),
                 "missing Co-Authored-By trailer in the final trailer block: "
                 "abc1234 26.13: short");
}

// git reads a paragraph that mixes prose and trailers as a trailer block only
// if one of the trailers is git-generated or configured
// (git-interpret-trailers(1)); neither of these is, so neither counts.
TEST_F(CommitSubjectsTest, AParagraphOfProseAndTrailersIsNotATrailerBlock) {
  RejectsMessage(
      "26.13: short",
      absl::StrCat("Did the work.\n\nSee the log.\n", kClaude, "\n", kSession),
      "missing Co-Authored-By trailer in the final trailer block: "
      "abc1234 26.13: short");
}

// Being a trailer exempts only Co-Authored-By and Claude-Session from 72
// columns.
TEST_F(CommitSubjectsTest, OnlyTwoTrailersAreExemptFromTheWidth) {
  RejectsMessage("26.13: short",
                 absl::StrCat("Did the work.\n\nReported-By: ",
                              Filler(kReportedByColumns), "\n", kClaude),
                 "body line 3 is 74 columns (max 72)");
  RejectsMessage("agents: short", "Did the work.",
                 "missing Co-Authored-By trailer in the final trailer block: "
                 "abc1234 agents: short");
  AcceptsMessage("agents: F985: an agent instruction edit",
                 absl::StrCat("Did the work.\n\n", kClaude));
}

// Every commit names its co-author: a human commit with no trailer is
// refused, and N/A is the value for no co-author.
TEST_F(CommitSubjectsTest, EveryCommitNamesItsCoAuthor) {
  RejectsMessage("26.13: short", "Did the work.",
                 "missing Co-Authored-By trailer in the final trailer block: "
                 "abc1234 26.13: short");
  AcceptsMessage("26.13: short",
                 absl::StrCat("Did the work.\n\n", kNoCoAuthor));
  AcceptsMessage("26.13: short",
                 "Did the work.\n\nCo-Authored-By: Jane Doe "
                 "<jane@example.invalid>");
}

// A value that is neither N/A nor Name <address> is refused and named.
TEST_F(CommitSubjectsTest, AMalformedCoAuthorValueIsRefused) {
  constexpr std::string_view kReason =
      "malformed Co-Authored-By value: abc1234 26.13: short";
  RejectsMessage(
      "26.13: short", "Did the work.\n\nCo-Authored-By: Jane Doe",
      "malformed Co-Authored-By value: abc1234 26.13: short (want N/A or "
      "Name <address>): Jane Doe; fix: write "
      "`Co-Authored-By: Name <address>`, or `Co-Authored-By: N/A` if no "
      "model wrote the commit; see docs/rules/style/commit-body.md\n");
  RejectsMessage("26.13: short", "Did the work.\n\nCo-Authored-By: N/A (human)",
                 kReason);
  RejectsMessage("26.13: short",
                 "Did the work.\n\nCo-Authored-By: <jane@example.invalid>",
                 kReason);
  RejectsMessage("26.13: short",
                 "Did the work.\n\nCo-Authored-By: Jane Doe "
                 "<jane@example.invalid>\nCo-Authored-By: Jane Doe <",
                 kReason);
}

// Git matches the key without regard to case, so the check does too, and
// judges every line that matches.
TEST_F(CommitSubjectsTest, TheKeyOfACoAuthorMatchesInAnyCase) {
  AcceptsMessage("26.13: short", "Did the work.\n\nCo-authored-by: N/A");
  RejectsMessage(
      "26.13: short",
      absl::StrCat("Did the work.\n\n", kNoCoAuthor, "\nco-authored-by: junk"),
      "malformed Co-Authored-By value: abc1234 26.13: short");
}

// A trailer under a bad spelling is refused on an agent commit too.
TEST_F(CommitSubjectsTest, ABadCoAuthorIsRefusedOnAnAgentCommitToo) {
  RejectsMessage("agents: short",
                 "Did the work.\n\nCo-Authored-By: Claude Haiku 5.5",
                 "malformed Co-Authored-By value: abc1234 agents: short");
}

// Subject-only input (--stdin, --stdin-log) carries no body, so the trailer is
// judged only on messages.
TEST_F(CommitSubjectsTest, SubjectOnlyInputIsNotJudgedOnTrailers) {
  EXPECT_EQ(RunOver("--stdin", "26.13: short\n").exit_code, 0);
}

// A Co-Authored-By line right under the subject is in the title paragraph, no
// trailer block to git (git-interpret-trailers(1)).
TEST_F(CommitSubjectsTest, ALineRightUnderTheSubjectIsNoTrailerBlock) {
  RejectsMessage("agents: short", kClaude,
                 "missing Co-Authored-By trailer in the final trailer block: "
                 "abc1234 agents: short");
}

// A `---` line in a body does not end the message (--no-divider,
// git-interpret-trailers(1)), so the trailers after it still count.
TEST_F(CommitSubjectsTest, ADividerLineDoesNotEndTheMessage) {
  AcceptsMessage("agents: short",
                 absl::StrCat("Did the work.\n\n---\n\n", kClaude));
}

// A git that fails is reported as such, not as a missing trailer: false(1)
// under git's name, so no script is written.
TEST_F(CommitSubjectsTest, AFailingGitIsReportedAsSuch) {
  std::string fake_bin = absl::StrCat(work_, "/fake-git-bin");
  fs::create_directories(fake_bin);
  fs::create_symlink("/bin/false", absl::StrCat(fake_bin, "/git"));
  // NOLINTNEXTLINE(concurrency-mt-unsafe): the test has one thread.
  std::string path = absl::StrCat(fake_bin, ":", std::getenv("PATH"));
  RejectsMessage("agents: short", absl::StrCat("Did the work.\n\n", kClaude),
                 "git interpret-trailers failed: abc1234 agents: short; fix: "
                 "check that `git interpret-trailers --parse` runs here and "
                 "that /tmp is writable, then check the commit again; see "
                 "docs/rules/style/commit-body.md\n",
                 {{"PATH", path}});
}

// A range is read with git: a PATH with none is no verdict (2) that names git,
// not an accepted range.
TEST_F(CommitSubjectsTest, ARangeWithNoGitOnPathIsNoVerdict) {
  std::string no_bin = absl::StrCat(work_, "/no-bin");
  fs::create_directories(no_bin);
  ScriptOutcome run = RunOver("HEAD~1..HEAD", "", {{"PATH", no_bin}});
  EXPECT_EQ(run.exit_code, 2) << run.output;
  EXPECT_THAT(run.output, HasSubstr("commit_subjects: "));
  EXPECT_THAT(run.output, HasSubstr("git"));
}

}  // namespace
}  // namespace dcfs
