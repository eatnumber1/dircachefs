// SPDX-License-Identifier: MIT
#ifndef DCFS_TOOLS_AGENTS_FOREMAN_BACKEND_H_
#define DCFS_TOOLS_AGENTS_FOREMAN_BACKEND_H_

// What the run owner (foreman_owner.h) needs of a CLI that runs one turn of a
// role: the command that starts the turn, and the result of the turn read
// from what the CLI printed and how it exited. A backend is a pure function
// of its arguments; the owner does the forking, the files and the journal.
// docs/plan/notes/foreman-cpp-design-2026-10-27.md, section 6, item 4.

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "tools/agents/foreman.pb.h"

namespace dcfs::foreman {

struct TurnRequest {
  std::string model;
  // What the role is told. The shell backend's prompt is its command line.
  std::string prompt;
  // The role may read but not edit or run anything.
  bool read_only = false;
  // The working directory of the turn: the lane.
  std::string directory;
  // The environment the owner has, as NAME=value.
  std::vector<std::string> environment;
};

// What the owner forks and execs.
struct TurnCommand {
  // The program's path; argv[0] is its name for itself.
  std::string program;
  std::vector<std::string> argv;
  // The whole environment of the turn, as NAME=value.
  std::vector<std::string> environment;
  // The working directory, "" to keep the owner's.
  std::string directory;
  // Standard input of the turn; it is closed after this text.
  std::string stdin_text;
};

// Whether `line` is JOB-COMPLETE, padding apart: the line a role ends with
// (TurnResult.job_complete, and the line report.md leaves out).
inline bool IsJobCompleteLine(std::string_view line) {
  return absl::StripAsciiWhitespace(line) == "JOB-COMPLETE";
}

class Backend {
 public:
  Backend() = default;
  Backend(const Backend &) = delete;
  Backend &operator=(const Backend &) = delete;
  Backend(Backend &&) = delete;
  Backend &operator=(Backend &&) = delete;
  virtual ~Backend() = default;

  // The command of a turn. kInvalidArgument or kFailedPrecondition when the
  // backend refuses the request: nothing is started then.
  virtual absl::StatusOr<TurnCommand> Command(
      const TurnRequest &request) const = 0;

  // The result of a turn that has exited with `exit_code` (128 plus the
  // signal when a signal ended it) and printed `events` on standard output.
  virtual absl::StatusOr<TurnResult> Read(std::string_view events,
                                          int exit_code) const = 0;
};

}  // namespace dcfs::foreman

#endif  // DCFS_TOOLS_AGENTS_FOREMAN_BACKEND_H_
