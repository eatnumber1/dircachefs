// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs a program for a Bazel action that wants its output in a file, or takes
// a failure for an answer. Bazel starts a program without a shell only when the
// program writes its own outputs and must succeed.
#ifndef DCFS_TOOLS_CAPTURED_RUN_H_
#define DCFS_TOOLS_CAPTURED_RUN_H_

#include <optional>
#include <span>
#include <string>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

struct CapturedRun {
  // The program, by its path, and its arguments.
  std::vector<std::string> argv;
  // The file that gets its standard output and error, as they came.
  std::string output;
  // What goes before the exit status on a line after the output, if it goes
  // there. The status is then an answer, and no failure.
  std::optional<std::string> status_prefix = std::nullopt;
  // The highest exit status that is no failure.
  int max_status = 0;
  // A file for one line, "status=N found=BOOL", and the text that is found or
  // not in the output. The status is then an answer, and no failure.
  std::string verdict = {};
  std::string find = {};
};

// Reads --output=FILE [--status_prefix=TEXT] [--max_status=N]
// [--verdict=FILE --find=TEXT] -- PROGRAM ARG...
absl::StatusOr<CapturedRun> ParseCapturedRun(
    std::span<const std::string> arguments);

// Runs it, with nothing on its standard input. The exit status for the action:
// 0, or the program's if that is a failure, whose output goes to standard error
// too; 128 plus the signal for one that died of it.
absl::StatusOr<int> RunCaptured(const CapturedRun &run);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CAPTURED_RUN_H_
