// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The runner's request: its test-list parser and the precedence between an
// explicit request and the kernel command line; the results reader's lines;
// and its accepted-outcome record (baseline.txt): the parser and the matching
// of an outcome pair against it. All of it is pure (no file, no syscall), so
// it runs on the host (pynfs_parser_test.cc); the readers of the files are
// pynfs_files.h's, tested in the guest (pynfs_file_test.cc).
#ifndef DCFS_THIRD_PARTY_PYNFS_PYNFS_TESTS_H_
#define DCFS_THIRD_PARTY_PYNFS_PYNFS_TESTS_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"

namespace dcfs {

// Parses one pynfs test code or flag per line, trimming each line's
// whitespace and skipping blank lines and lines starting with '#'. No code is
// an error (a list of comments alone is not a request).
absl::StatusOr<std::vector<std::string>> ParsePynfsTestList(
    std::string_view text);

// The two server suites of the pinned tree. The runner and baseline.txt name
// them "40" (nfs4.0/servertests) and "41" (nfs4.1/server41tests); their code
// spaces overlap (REBT1 is in both), so a code is always named with its
// suite.
enum class PynfsSuite { k40, k41 };

// The word PynfsSuite is named by: "40" or "41".
std::string_view PynfsSuiteId(PynfsSuite suite);

// The suite "40" or "41" names; any other word is an error.
absl::StatusOr<PynfsSuite> ParsePynfsSuite(std::string_view id);

// The class a test of a complete run ends with: one of testmod's
// Result.outcome_names words PASS, WARNING, OMIT, FAILURE and UNSUPPORTED
// (nfs4.0/lib/testmod.py and nfs4.1/testmod.py of pynfs-0.5). The table's
// other words name a test never considered, one still running or one
// waiting on a circular dependency. testmod's runtests considers every test
// of the suite, and testserver.py exits nonzero when a test is left
// running, so of those only the last can reach the reader of a run that
// exited 0; the parsers refuse it.
enum class PynfsClass { kPass, kWarning, kOmit, kFailure, kUnsupported };

// testmod's word for the class.
std::string_view PynfsClassName(PynfsClass outcome);

// The class one of those five words names; any other word is an error.
absl::StatusOr<PynfsClass> ParsePynfsClass(std::string_view word);

// One test's outcome on one export, as the results reader prints it.
struct PynfsOutcome {
  PynfsClass outcome;
  absl::Duration time;
  std::string msg;
};

// One line of the results reader's output: the test's code and its outcome.
struct PynfsResult {
  std::string code;
  PynfsOutcome outcome;
};

// Parses the results reader's output, one line per test: CODE, the outcome
// class, the run time in whole milliseconds and the message, separated by
// tabs (the message may be empty). A line that is not that shape is an
// error naming it.
absl::StatusOr<std::vector<PynfsResult>> ParsePynfsResults(
    std::string_view text);

// One line of baseline.txt, whose header gives the format and when an entry
// is allowed. It accepts one outcome pair for one (suite, code) only when
// each failing side's message carries `message`, with every run of spaces,
// tabs and carriage returns in it read as one space. A PASS or WARNING side
// has no failure to compare and is exempt. A failing pair that no entry
// accepts fails the target. A why that starts "UNCOVERED <row>: " marks a
// code that ran on nothing: `uncovered_row` is the follow-up row that ends
// it, not part of `why`, and is absent for every other entry.
struct PynfsBaselineEntry {
  std::string code;
  PynfsSuite suite;
  PynfsClass plain;
  PynfsClass dcfs;
  std::string message;
  std::string why;
  std::optional<std::string> uncovered_row;
};

// Parses baseline.txt's text: '#' lines are comments, every other line needs
// the four fields, a message, a bar ("|") and a why, none of them empty. The
// first bar ends the message. A line that lacks one, names a suite other than
// 40 or 41 or a class that is not one of PynfsClass's words, or has an
// "UNCOVERED" marker without a "<row>:", is an error naming it.
absl::StatusOr<std::vector<PynfsBaselineEntry>> ParsePynfsBaseline(
    std::string_view text);

// The entry that accepts `plain` and `dcfs` as the outcome pair of the code
// in the suite (the classes, and the message in each failing side), or null
// when none does.
const PynfsBaselineEntry *absl_nullable FindPynfsBaseline(
    const std::vector<PynfsBaselineEntry> &baseline, PynfsSuite suite,
    std::string_view code, const PynfsOutcome &plain, const PynfsOutcome &dcfs);

// The request the runner's arguments or the kernel command line give: the
// explicit request wins, then the kernel command line's codes; none when
// both are empty, and the checked-in list is the request (pynfs_files.h).
std::optional<std::vector<std::string>> PynfsRequestOverride(
    const std::vector<std::string> &explicit_request,
    const std::vector<std::string> &cmdline_codes);

// The runner's --serverhelperarg: pynfs's serverhelper() runs the helper with
// this word before its request (nfs4.0/servertests/environment.py and
// nfs4.1/server41tests/environment.py of pynfs-0.5). It marks the call as
// pynfs's, because "reboot" alone is also a pynfs test flag a caller may ask
// the runner to run.
inline constexpr std::string_view kPynfsServerHelperArg =
    "--serverhelper-request";

// Whether the runner's arguments are pynfs asking it, as its serverhelper, to
// reboot the server.
bool IsPynfsServerHelperReboot(const std::vector<std::string> &args);

// Whether they are pynfs asking it, as its serverhelper, to return once the
// server's grace period is over (the request the patched st_reboot.py makes
// after its own sleep).
bool IsPynfsServerHelperWaitGraceEnd(const std::vector<std::string> &args);

}  // namespace dcfs

#endif  // DCFS_THIRD_PARTY_PYNFS_PYNFS_TESTS_H_
