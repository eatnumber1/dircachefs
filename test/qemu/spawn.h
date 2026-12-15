// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_SPAWN_H_
#define TEST_QEMU_SPAWN_H_

#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/statusor.h"

namespace dcfs::testonly {

// What of a child's output Spawn collects.
enum class SpawnCapture {
  kNothing,  // both streams are the test's own
  kStdout,   // its standard output; its standard error is the test's own
  kOutput,   // its standard output and error, interleaved
};

// Where the child starts and what it reads, beyond the test's own state.
struct SpawnOptions {
  SpawnCapture capture = SpawnCapture::kOutput;
  // The file the child reads as standard input: /dev/null if empty. Opened
  // as the child starts, so a relative path is relative to `directory`.
  std::string_view stdin_file;
  // The directory the child starts in; empty for the test's.
  std::string_view directory;
  // Variables (name, value) added to, or replacing in, the test's
  // environment; with `replace_environment`, the child's whole environment.
  // The test's own is the environment it started with, not changes made
  // since (EnvironmentOfThisProcess).
  std::span<const std::pair<std::string, std::string>> environment;
  bool replace_environment = false;
};

struct SpawnResult {
  int wait_status = 0;  // as wait(2) gives it; decode with WIF* and W*
  std::string output;   // what `capture` asked for
};

// Runs the program at `path` (not searched for) with `argv` (argv[0] is the
// name it sees) and waits for it. The error is that of starting the child
// (a program that cannot be executed, a directory or an input file that
// cannot be entered or opened) or of reading its output or waiting for it.
// The test links no more of dcfs than this: a host test does not link the
// kernel layer (//tools:repo_shape_test), so this is posix_spawn(3) through
// //dcfs:syscalls_process and nothing of the daemon.
absl::StatusOr<SpawnResult> Spawn(std::string_view path,
                                  std::span<const std::string> argv,
                                  const SpawnOptions &options = {});

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_SPAWN_H_
