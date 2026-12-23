// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How the tools of //tools that run git (the weakens check and the gated-files
// check) start a program: a CommandRunner, so that their unit tests script the
// processes. ProcessRunner (process_runner.h) is the one that forks.
#ifndef DCFS_TOOLS_COMMAND_RUNNER_H_
#define DCFS_TOOLS_COMMAND_RUNNER_H_

#include <cstddef>
#include <span>
#include <string>

#include "absl/status/statusor.h"

namespace dcfs {

struct CommandResult {
  int exit_code = 0;
  std::string output = {};  // standard output and standard error together
};

// Runs `argv` (a program found on PATH, then its arguments) to the end. A
// non-zero exit code is a result; an error Status means the program could not
// be run.
class CommandRunner {
 public:
  // Copyable and movable: the fakes of the unit tests are values.
  CommandRunner() = default;
  CommandRunner(const CommandRunner &) = default;
  CommandRunner &operator=(const CommandRunner &) = default;
  CommandRunner(CommandRunner &&) = default;
  CommandRunner &operator=(CommandRunner &&) = default;
  // Out of line, in command_runner.cc, so that the vtable is emitted once.
  virtual ~CommandRunner();
  virtual absl::StatusOr<CommandResult> Run(
      std::span<const std::string> argv) = 0;
};

// git's exit code for a fatal error, such as `git show` of a path that is not
// in the revision: measured on git 2.43.0 (docs/plan/notes/
// magic-numbers-2026-10-23.md, "Exit codes and mask sources").
inline constexpr int kGitFatal = 128;
// The width of the commit ids a report prints: chosen, 12 hex digits.
inline constexpr std::size_t kShortIdLength = 12;

}  // namespace dcfs

#endif  // DCFS_TOOLS_COMMAND_RUNNER_H_
