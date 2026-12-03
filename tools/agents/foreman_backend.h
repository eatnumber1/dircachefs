// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_AGENTS_FOREMAN_BACKEND_H_
#define DCFS_TOOLS_AGENTS_FOREMAN_BACKEND_H_

// What the run owner (foreman_owner.h) needs of a CLI that runs one turn of a
// role: the command that starts the turn, and the result of the turn read
// from what the CLI printed and how it exited. A backend is a pure function
// of its arguments; the owner does the forking, the files and the journal.
// docs/plan/notes/foreman-cpp-design-2026-10-27.md, section 6, item 4.

#include <cstddef>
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

// Whether `line` is JOB-COMPLETE, in whitespace or matched emphasis: the line a
// role ends with (TurnResult.job_complete, and the line report.md leaves out).
// The emphasis is the same run of `*`, `_` and backticks on both sides, as
// foreman.py's is_job_complete_line (JOB_COMPLETE_EMPHASIS) takes it; a model
// ended a review with "**JOB-COMPLETE**" (CommonMark spec, "Emphasis and
// strong emphasis" and "Code spans", https://spec.commonmark.org/0.31.2/).
inline bool IsJobCompleteLine(std::string_view line) {
  constexpr std::string_view kEmphasis = "*_`";
  constexpr std::string_view kMarker = "JOB-COMPLETE";
  line = absl::StripAsciiWhitespace(line);
  size_t marker_at = line.find_first_not_of(kEmphasis);
  if (marker_at == std::string_view::npos) return false;
  std::string_view emphasis = line.substr(0, marker_at);
  line.remove_prefix(marker_at);
  return line.starts_with(kMarker) && line.substr(kMarker.size()) == emphasis;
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
