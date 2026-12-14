// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the tests of the host scripts (.github/ci/*.sh, busybox) share: a
// script is run as a subprocess through dcfs::RunProgram and what it exits
// with and prints is what the test judges.
#ifndef DCFS_TOOLS_SCRIPT_TEST_H_
#define DCFS_TOOLS_SCRIPT_TEST_H_

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "test/qemu/spawn.h"

namespace dcfs::script_test {

// How a program ended and what it printed: the exit status, or 128 plus the
// signal for a death by signal as a shell reports it.
// What of the child's output a run collects (test/qemu/spawn.h).
using Capture = testonly::SpawnCapture;

struct Outcome {
  int exit_code = 0;
  std::string output;
};

// Where the program starts and what it reads, beyond RunProgram's own.
struct Options {
  Capture capture = Capture::kOutput;
  // The file standard input reads, or /dev/null if empty.
  std::string_view stdin_file;
  std::string_view directory;
  std::span<const std::pair<std::string, std::string>> environment;
  bool replace_environment = false;
};

// Runs the program at `path` (not searched for) with `args` after its name.
absl::StatusOr<Outcome> RunScript(std::string_view path,
                                  const std::vector<std::string> &args,
                                  const Options &options = {});

// The environment variable `name`, or "" if it is not set.
std::string Env(std::string_view name);

// The absolute path the environment variable `name` holds (a Bazel rootpath
// of the runfiles, which are the working directory when the test starts).
// Empty if it is not set.
std::string PathFromEnv(std::string_view name);

// A new empty directory `name` under TEST_TMPDIR, and its path.
absl::StatusOr<std::string> NewDirectory(std::string_view name);

// Makes the file at `path` with `contents`, and parent directories as needed.
absl::Status WriteFile(std::string_view path, std::string_view contents);

// Sets the modification time of the file at `path` to `seconds` and
// `nanoseconds` since the epoch, or to now if `seconds` is negative.
absl::Status SetModificationTime(std::string_view path, int64_t seconds,
                                 int64_t nanoseconds = 0);

// The whole contents of the file at `path`.
absl::StatusOr<std::string> ReadFile(std::string_view path);

// The bytes the file at `path` occupies on disk: its blocks of 512 bytes
// (stat(2) st_blocks), not its apparent size.
absl::StatusOr<int64_t> DiskBytes(std::string_view path);

}  // namespace dcfs::script_test

#endif  // DCFS_TOOLS_SCRIPT_TEST_H_
