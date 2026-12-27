// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the tests of the guard share: a process table made of files, and the
// input of the hook.
#ifndef DCFS_TOOLS_AGENTS_GUARD_CASES_TESTONLY_H_
#define DCFS_TOOLS_AGENTS_GUARD_CASES_TESTONLY_H_

#include <sys/types.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tools/agents/bash_guard.h"
#include "tools/agents/process_table.h"

namespace dcfs {

inline constexpr std::string_view kHome = "/home/test";
inline constexpr std::string_view kMain = "/home/test/dircachefs";
inline constexpr std::string_view kLane = "/home/test/dircachefs/lanes/lane-8";
inline constexpr std::string_view kOtherLane =
    "/home/test/dircachefs/lanes/lane-9";

// The agent that runs the hook, and the hook.
inline constexpr pid_t kCaller = 50;
inline constexpr pid_t kHook = 60;
// Another lane's agent, and what it runs: a `sleep 600` with a session of its
// own.
inline constexpr pid_t kOtherAgent = 4200;
inline constexpr pid_t kForeign = 4242;

struct FakeProcess {
  pid_t pid = 0;
  std::string_view name;
  // Where it works. Empty: its entry has none that can be read.
  std::string_view directory;
  pid_t parent = kOtherAgent;
  // 0: it leads one of its own.
  pid_t session = 0;
  // Empty: its name.
  std::string_view command_line = {};
  // The session of Claude Code in its environment, or nullopt for no such
  // file.
  std::optional<std::string_view> launched_by = std::nullopt;
};

// A process table under a new directory.
class FakeProcesses {
 public:
  // The table of the four processes above.
  FakeProcesses();

  // Adds a process, or replaces the one with its number.
  void Add(const FakeProcess &process) const;

  // Writes the file `name` of a process.
  void Write(pid_t pid, std::string_view name, std::string_view text) const;

  // Makes the file `name` of a process one that cannot be read.
  void Break(pid_t pid, std::string_view name) const;

  // The table as the process `self` of `user` reads it.
  ProcessTable Table(pid_t self, uid_t user) const;
  ProcessTable Table() const;

  const std::string &root() const { return root_; }

 private:
  std::string root_;
};

struct HookCall {
  std::string_view command;
  std::string_view directory = kLane;
  std::string_view tool = "Bash";
  std::string_view agent = {};
};

// What Claude Code gives the hook for `call`.
std::string HookInput(const HookCall &call);

// The rules that `verdict` refuses for, in order.
std::vector<std::string> RulesOf(const GuardVerdict &verdict);

}  // namespace dcfs

#endif  // DCFS_TOOLS_AGENTS_GUARD_CASES_TESTONLY_H_
