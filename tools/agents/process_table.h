// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The process table, /proc, as the guard reads it to tell whose a process is.
#ifndef DCFS_TOOLS_AGENTS_PROCESS_TABLE_H_
#define DCFS_TOOLS_AGENTS_PROCESS_TABLE_H_

#include <sys/types.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

// Whether `command_line` is that of an agent: Claude Code, OpenCode or agy.
bool IsAgent(std::string_view command_line);

// The name of the lane that `directory` is in or is, as `lane-9`, or empty. A
// lane's `.gate` tree is the lane's.
std::string LaneOf(std::string_view directory);

// Whether `path` is `directory` or below it.
bool IsUnder(std::string_view path, std::string_view directory);

struct ProcessTableOptions {
  std::string root = "/proc";
  // The process of the hook.
  pid_t self = 0;
  // Whose orphans may be stopped.
  uid_t user = 0;
};

// What a program that names processes by a pattern matches.
struct ProcessPattern {
  std::string pattern;
  // Whether it is matched with the command line and not with the name.
  bool full = false;
  bool exact = false;
  bool ignores_case = false;
};

// The caller is the agent nearest above the hook. A process is the caller's if
// no other agent is between the two: an agent may stop the worker that it
// started, and not what runs inside that worker.
//
// An error is an entry that is there and cannot be read or understood.
class ProcessTable {
 public:
  struct Entry {
    pid_t parent = 0;
    pid_t session = 0;
  };
  struct Caller {
    // The session, if the caller leads it.
    std::optional<pid_t> session = std::nullopt;
    // The process it is, if there is one.
    std::optional<pid_t> top = std::nullopt;
  };

  explicit ProcessTable(ProcessTableOptions options);

  // The table of the machine, read by this process.
  static ProcessTable OfThisProcess();

  // nullopt if the process is gone.
  absl::StatusOr<std::optional<Entry>> Read(pid_t pid) const;

  // The working directory. An error if the process is gone.
  absl::StatusOr<std::string> Directory(pid_t pid) const;

  // The command line, or the name if that is empty; nullopt if it is gone.
  absl::StatusOr<std::optional<std::string>> CommandLine(pid_t pid) const;

  // The name, or `?` if the process is gone.
  absl::StatusOr<std::string> Name(pid_t pid) const;

  // The processes above `pid`, the nearest first.
  absl::StatusOr<std::vector<pid_t>> Ancestors(pid_t pid) const;

  // With no agent above the hook, which then a person ran, the caller is the
  // hook's parent. It is nobody if that leads a session: every process that a
  // person started from that terminal is below it.
  absl::StatusOr<Caller> FindCaller() const;

  // Whether the caller started `pid`, or it is gone. A process that a session
  // of Claude Code started is that session's in every lane: they all inherit
  // its CLAUDE_CODE_SESSION_ID.
  absl::StatusOr<bool> IsCallers(pid_t pid) const;

  // The directory that says whose `pid` is: its own if that is in a lane or in
  // `repository`, else that of the nearest process above it in a lane. A Bazel
  // test runs in the output base, below the server of its lane.
  absl::StatusOr<std::string> OwningDirectory(
      pid_t pid, std::string_view repository) const;

  // Why `pid`, whose owning directory is `directory`, is an orphan: a run of
  // the user in a lane that outlived what started it, when no agent is alive
  // above it, in its session or in its lane. nullopt if it is none.
  absl::StatusOr<std::optional<std::string>> WhyOrphan(
      pid_t pid, std::string_view directory) const;

  // The processes that `pattern` matches, the hook left out. An error if it is
  // no regular expression.
  absl::StatusOr<std::vector<pid_t>> Matching(
      const ProcessPattern &pattern) const;

 private:
  std::string PathOf(pid_t pid, std::string_view name) const;
  absl::StatusOr<std::optional<std::string>> ReadFile(
      pid_t pid, std::string_view name) const;
  absl::StatusOr<std::vector<pid_t>> All() const;
  absl::StatusOr<bool> RunsAgent(pid_t pid) const;
  absl::StatusOr<std::optional<pid_t>> AgentAbove(pid_t pid) const;
  absl::StatusOr<bool> IsUsers(pid_t pid) const;
  // Why `pid` counts as left behind by what started it, or nullopt.
  absl::StatusOr<std::optional<std::string>> WhyLeft(pid_t pid,
                                                     const Entry &entry) const;
  // The session of Claude Code that started `pid`, or empty if none is known.
  std::string LaunchingSession(pid_t pid) const;
  absl::StatusOr<bool> HasLiveAgent(std::string_view lane) const;

  ProcessTableOptions options_;
};

}  // namespace dcfs

#endif  // DCFS_TOOLS_AGENTS_PROCESS_TABLE_H_
