// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_PJDFSTEST_H_
#define TEST_QEMU_GUEST_PJDFSTEST_H_

// Runs a shard of pjdfstest (github.com/pjd/pjdfstest: chmod, chown, link,
// mkdir, open, rename, unlink and more, about 8,800 checks) in a directory of
// any file system.
//
// A check is named "<dir>/<file>.t:<n>", as in "chmod/00.t:42": the test file
// below the suite's tests/ and the number of the check in that file.

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

// What a run of some test files saw.
struct PjdfstestRun {
  size_t checks = 0;
  absl::btree_set<std::string> failures;
};

// The test files of `shard` below `tests`, as "<dir>/<file>.t", sorted.
// `table` is the text of a table of shards: one "<shard> <regex>" per line,
// the regex matched at the start of a test file's name, the first line that
// matches taking the file; empty lines and lines starting with '#' are no
// lines of it. NotFound if the shard has no file.
absl::StatusOr<std::vector<std::string>> PjdfstestShard(
    const std::string &tests, std::string_view table, std::string_view shard);

// The number that `counts`, lines of "<shard> <number>", gives `shard`.
// NotFound if it gives none.
absl::StatusOr<size_t> PjdfstestChecks(std::string_view counts,
                                       std::string_view shard);

// The checks that `list` names, one per line, of those in `files`.
absl::btree_set<std::string> PjdfstestListed(
    std::string_view list, std::span<const std::string> files);

// Runs `files` of `tests` one after another in `directory`, an empty directory
// of the file system under test. `shell` is the command that a test file's path
// is appended to: a shell's own path and what it needs before the script's.
absl::StatusOr<PjdfstestRun> RunPjdfstest(std::span<const std::string> shell,
                                          const std::string &tests,
                                          std::span<const std::string> files,
                                          const std::string &directory);

// The suite as a guest has it.
struct PjdfstestSuite {
  // The directory with what Bazel put into the guest: the suite's program
  // (stripped_pjdfstest/pjdfstest), its scripts (pjdfstest_tests, a zip file),
  // guest/pjdfstest.shards and guest/pjdfstest.checks.
  std::string data;
  // As RunPjdfstest's.
  std::vector<std::string> shell = {"/bin/busybox", "sh"};
};

// Unpacks the scripts beside the program, where they look for it, and gives
// the guest, which has no /etc, the users and groups that they look up by name.
absl::Status InstallPjdfstest(const PjdfstestSuite &suite);

// The checks of a shard that failed, and those that were listed to.
struct PjdfstestFailures {
  absl::btree_set<std::string> seen;
  absl::btree_set<std::string> listed;
};

// Runs `shard` of the installed `suite` in `directory`, as RunPjdfstest does.
// `list` names the checks that are to fail, those of other shards too. An error
// if not as many checks ran as guest/pjdfstest.checks says: a suite that
// stopped early fails fewer.
absl::StatusOr<PjdfstestFailures> RunPjdfstestShard(
    const PjdfstestSuite &suite, std::string_view shard, std::string_view list,
    const std::string &directory);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_PJDFSTEST_H_
