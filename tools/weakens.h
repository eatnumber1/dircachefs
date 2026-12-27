// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The test-weakening check (followup F282): every commit of a slice lists the
// test cases it deletes, the assertion statements it loses and the expected
// values it changes in a looser assertion, and the slice is refused unless
// each finding is waived: by a `Weakens:` reason of its own commit, or by one
// of another commit of the slice that names its file or its test; a bare
// `none` is no reason (docs/rules/process/test-weakening.md). Statements are
// read whole from the
// files, not paired from the diff's lines. The logic only; the git processes
// are run by a CommandRunner, so the unit tests script them.
#ifndef DCFS_TOOLS_WEAKENS_H_
#define DCFS_TOOLS_WEAKENS_H_

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "tools/command_runner.h"

namespace dcfs {

// Whether `path` is a file whose changed strings and removed cases the weakens
// check reads: test sources, BUILD files, and everything under test/,
// testdata/ and testonly/, among others. A reworded string in production code
// is no changed expectation.
bool IsTestFile(std::string_view path);

// A line of a diff hunk: `-` (removed), `+` (added) or ` ` (context); the text
// without the sign.
struct DiffHunkLine {
  char marker = ' ';
  std::string text = {};
  int old_line = 0;  // the line in the old file (a `-` or ` ` line)
  int new_line = 0;  // the line in the new file (a `+` or ` ` line)
};

// A hunk of a file diff, as `git diff -U0` prints it.
struct DiffHunk {
  int old_start = 0;  // the first line of the hunk in the old file
  int old_count = 0;  // and its lines there
  int new_start = 0;  // in the new file
  int new_count = 0;
  std::vector<DiffHunkLine> lines;
};

// One file of a commit's diff.
struct FileDiff {
  std::string path;
  std::vector<DiffHunk> hunks = {};
  // The file before and after the commit, read to see which multi-line
  // literal a hunk starts inside (empty when it is absent or not read).
  std::string old_contents = {};
  std::string new_contents = {};
};

// The files a commit changes, read from the `git diff-tree -p -U0` output of
// the commit. An error Status is a diff git printed that cannot be read.
absl::StatusOr<std::vector<FileDiff>> ParseWeakensDiff(std::string_view diff);

// The test a removed or added line declares, or none:
//
// GtestCase: a gtest declaration (`TEST`, `TEST_F`, `TEST_P`, `TYPED_TEST`),
//   named `suite.case`. A comment line declares none.
// PythonTest: a `def test_...(` line, named by the function.
// ShellTest: a `name() {` or `function name {` line whose name starts `test_`
//   or `check_` or ends `_test`, named by the function.
// StarlarkTest: a BUILD-file line that calls a macro whose name ends `_test`,
//   named by the macro. The call's `name = "..."` attribute, when it has one,
//   is the identity the caller looks for (NameAttribute reads it).
std::optional<std::string> GtestCase(std::string_view line);
std::optional<std::string> PythonTest(std::string_view line);
std::optional<std::string> ShellTest(std::string_view line);
std::optional<std::string> StarlarkTest(std::string_view line);

// The `name = "..."` attribute of a Starlark call's lines, or none.
std::optional<std::string> NameAttribute(std::span<const std::string> lines);

// Whether a line asserts an expected value: an EXPECT_ or ASSERT_ macro, a
// self.assert* call, or a line that is one string literal (an
// expected-output line).
bool IsAssertion(std::string_view line);

// The line with its string and char literals replaced by S, its numeric
// literals by N, its EXPECT_ and ASSERT_ macro names by M and its Python
// assert methods by `assert`, so that two assertion lines that differ only in
// a literal or in the operator they assert normalize alike.
std::string NormalizeAssertion(std::string_view text);

// The reason of the commit's `Weakens:` trailer, or none: the trailer is a
// line `Weakens: REASON` of the message's last paragraph, with a non-empty
// REASON that is a reason. `none` followed by nothing or by punctuation or a
// dash only (`none.`, `none -`, in any case) is a claim that nothing is
// weakened, and a line that ends in the literal `WHY` or `REASON` of the
// form it was copied from is no reason: neither waives. `none: WHY` and
// `none; WHY`, with a reason in place of WHY, are the form for a finding that
// is no weakening, and waive.
std::optional<std::string> WeakensWaiver(std::string_view message);

enum class WeakensFindingKind {
  kDeletedTest,
  kChangedValue,
  kLoosened,
  kRemovedAssertion
};

// What a commit does to a test: a test case it deletes (name set, new_text
// empty), an expected value it changes (name empty, the two lines set), an
// assertion statement it removes from a function that stays (kRemovedAssertion:
// `name` is the function, old_text the statement's lines, new_text empty) or
// an expectation it loosens (kLoosened).
struct WeakensFinding {
  WeakensFindingKind kind;
  std::string name = {};  // the test case, for kDeletedTest
  std::string file;
  int line = 0;  // the removed line, in the old file
  std::string old_text = {};
  std::string new_text = {};  // the added line, for kChangedValue
  // For kRemovedAssertion: how many statements of the function have this
  // text (one finding is made for all of them).
  int count = 1;
  // For kLoosened (an expectation file, weakens_lists.h): the entry, in
  // `name`, the old and new line of it in the texts (the new one empty for a
  // removed budget), and the rule of the file's kind that it breaks.
  std::string rule = {};
  // For a kDeletedTest or kChangedValue of a test source other than a BUILD
  // file: the test case the removed line is in, in the commit's parent (empty
  // when none, or when the finding is of another kind). CheckWeakens drops a
  // finding whose case the slice's base lacks: the slice added it.
  std::string test_case = {};
  // For a kDeletedTest of a target named in a BUILD file: its label,
  // //PACKAGE:NAME, which the presubmit asks for in a `Weakens:` line when
  // the test ran at BASE and does not at TIP (tools/test_label.h). Empty when
  // the call has no name attribute: a macro names what it builds.
  std::string label = {};
  // For a kDeletedTest: `name` is no test case but an entry that a list of a
  // BUILD or .bzl file lost, from which tests are made (weakens_rosters.h).
  bool from_roster = false;
};

// What waives a finding: the reason of its own commit, or the reason of
// another commit of the range that names its file or its test.
struct WeakensWaived {
  bool waived = false;
  std::string by;      // the commit whose reason waives; empty: its own
  std::string reason;  // that reason, when `by` is set
  std::string names;   // what the reason names: the file or the test
  // For a deleted target whose waiver does not name its label: the label the
  // presubmit will ask for. A waiver that holds only warns; one the diff shows
  // whole (a native rule with a literal name) does not hold.
  std::string missing_label = {};
};

// One commit of the slice that weakens a test.
struct WeakensCommit {
  std::string id;
  std::vector<WeakensFinding> findings = {};
  // The Weakens: reason, when it waives.
  std::optional<std::string> waiver = std::nullopt;
  // For each finding, what waives it (empty in a commit made by hand: the
  // waiver, if any, waives all).
  std::vector<WeakensWaived> waived = {};
  // The message has a `Weakens:` line that is not read: it is outside the
  // last paragraph.
  bool misplaced_waiver = false;
  // Its `Weakens:` line is a bare `none`, a claim that nothing is weakened,
  // or still has the `WHY` or `REASON` it was copied with: neither is a
  // reason.
  bool bare_claim = false;
  bool placeholder = false;

  bool IsWaived(size_t finding) const {
    return finding < waived.size() ? waived[finding].waived
                                   : waiver.has_value();
  }
  bool Accepted() const;
};

struct WeakensOptions {
  // The slice's first commit (any revision git resolves) and its last; both
  // are given.
  std::string first;
  std::string last;
};

// A `Weakens:` line that is written as a waiver of a lost test and that the
// presubmit cannot use, whatever the tests that run (weakens_waiver.h).
struct WeakensUnusable {
  std::string commit;
  std::string text;
  std::string problem;
};

// The commits of the slice that weaken a test, each with its findings and its
// waiver. An error Status means the check could not be made; a slice that
// fails it is a WeakensReport that is rejected.
struct WeakensReport {
  std::string first = {};  // full commit ids
  std::string last;
  std::vector<WeakensCommit> commits = {};  // the commits that have findings
  // The waivers of the slice's messages that can waive no test in the
  // presubmit.
  std::vector<WeakensUnusable> unusable = {};

  bool Accepted() const;
};

// The exit code of a rejected slice: the contract the tool states (0
// accepted, 3 rejected, 2 no verdict), as the test-first check's.
inline constexpr int kWeakensRejected = 3;

// Checks every commit of the slice, from the first (included) to the last
// (included).
absl::StatusOr<WeakensReport> CheckWeakens(CommandRunner &runner,
                                           const WeakensOptions &options);

// The report as the text a merge record quotes.
std::string FormatWeakensReport(const WeakensReport &report);

}  // namespace dcfs

#endif  // DCFS_TOOLS_WEAKENS_H_
