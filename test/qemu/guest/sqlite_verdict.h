// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The verdict on one SQLite test file run natively and through dcfs
// (docs/plan/notes/sqlite-testfixture-design-2026-10-31.md, "What counts as a
// dcfs failure" and "Main's rulings (c)"): a dcfs failure is a difference from
// the native run, never an absolute pass or fail, and a run that gave no
// answer is never a pass.
#ifndef TEST_QEMU_GUEST_SQLITE_VERDICT_H_
#define TEST_QEMU_GUEST_SQLITE_VERDICT_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_set.h"

namespace dcfs {

// How the testfixture process ended.
struct TestfixtureExit {
  enum class Kind {
    kExited,    // exit(code)
    kSignaled,  // killed by signal `code` (a crash)
    kTimedOut,  // the guest's own deadline for the file passed
  };
  Kind kind = Kind::kExited;
  // The exit status for kExited, the signal number for kSignaled, unused for
  // kTimedOut.
  int code = 0;

  bool operator==(const TestfixtureExit &) const = default;
};

// What one testfixture run printed, as the verdict reads it.
struct TestfixtureResult {
  TestfixtureExit exit;
  // False when no `N errors out of M tests` line was printed (a crash, a
  // timeout or output that is not the testfixture's); then the counts are 0.
  bool has_summary = false;
  int64_t errors = 0;
  int64_t tests_run = 0;
  // The names after `!Failures on these tests:`, sorted and without
  // duplicates. Empty when the line is absent, as it is when errors is 0.
  std::vector<std::string> failed_names = {};

  bool operator==(const TestfixtureResult &) const = default;
};

// Reads the testfixture's stdout and how it ended. Never fails: output it
// cannot read gives has_summary == false, which Judge treats as no answer or
// as a dcfs failure by which side it is.
TestfixtureResult ParseTestfixtureOutput(std::string_view stdout_text,
                                         TestfixtureExit exit);

enum class Verdict {
  // Same tests run, same failed names, and every name native failed is in
  // known_backing_failures (or there is none): the backing's failures, which
  // dcfs repeats or does not repeat, are accepted.
  kSame,
  // As kSame, but native failed a name that known_backing_failures does not
  // list: the caller triages it (list it with its reason, or it is a bug).
  kSameUnlisted,
  // dcfs failed a name native passed, ran more or fewer tests, exited
  // non-zero where native did not, crashed, or timed out where native did
  // not.
  kDcfsFailure,
  // Native gave no usable reference, or dcfs's run was never made. Never a
  // pass.
  kNoAnswer,
};

// `native` and `dcfs` are nullopt when the guest never reached the file.
// A dcfs run that ended without a summary line while native has one is a
// dcfs failure, not no answer: a dcfs crash mid-file looks like that, and
// calling it no answer would hide it.
Verdict Judge(const std::optional<TestfixtureResult> &native,
              const std::optional<TestfixtureResult> &dcfs,
              const absl::flat_hash_set<std::string> &known_backing_failures);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_SQLITE_VERDICT_H_
