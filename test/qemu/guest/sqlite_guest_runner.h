// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Shared guest harness for running SQLite's own test files natively on the
// backing filesystem and through dcfs, then comparing verdicts
// (docs/plan/notes/sqlite-testfixture-design-2026-10-31.md).
#ifndef TEST_QEMU_GUEST_SQLITE_GUEST_RUNNER_H_
#define TEST_QEMU_GUEST_SQLITE_GUEST_RUNNER_H_

#include <optional>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "test/qemu/guest/sqlite_verdict.h"

namespace dcfs {

// One testfixture run: parsed stdout/exit verdict and wall seconds elapsed.
struct SqliteFileRun {
  TestfixtureResult result;
  double seconds = 0;
};

// Native and dcfs runs of one SQLite test file, with the daemon's log and
// verdict from Judge.
struct SqliteComparison {
  SqliteFileRun native;
  SqliteFileRun dcfs;
  std::string daemon_log;
  Verdict verdict = Verdict::kNoAnswer;
};

// Returns VALUE for NAME=VALUE on /proc/cmdline, or std::nullopt if absent.
absl::StatusOr<std::optional<std::string>> SqliteCmdlineValue(
    std::string_view name);

// Mounts //test/qemu:sqlite_rootfs at /sqlite_root and creates the native
// directory on TEST_TMPDIR.
absl::Status PrepareSqliteGuest();

// Returns the human-readable name of `verdict`.
std::string_view SqliteVerdictName(Verdict verdict);

// Runs `file` natively on the backing disk, starts a fresh dcfs mount over a
// sibling directory on the same disk, runs `file` through dcfs, unmounts,
// prints SQLITE-SUMMARY, and returns both runs and the daemon log.
absl::StatusOr<SqliteComparison> RunSqliteComparison(std::string_view file);

// Formats a diagnostic summary of `comparison` for test failure messages.
std::string FormatSqliteComparisonFailure(std::string_view file,
                                          const SqliteComparison &comparison);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_SQLITE_GUEST_RUNNER_H_
