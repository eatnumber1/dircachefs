// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents/process_table.h"

#include <sys/stat.h>
#include <sys/types.h>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/strings/strip.h"
#include "bedrock/proc_file.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "re2/re2.h"
#include "tools/directories.h"

namespace dcfs {
namespace {

// The process that takes over a process whose parent has ended.
constexpr pid_t kInit = 1;
// More than any real process has, so that a table that changes while it is
// read ends the walk.
constexpr size_t kMostAncestors = 64;

// `raw`, whose words end with a NUL, as one line.
std::string LineOfWords(std::string_view raw) {
  std::string line =
      absl::StrReplaceAll(raw, {{std::string_view("\0", 1), " "}});
  absl::StripAsciiWhitespace(&line);
  return line;
}

}  // namespace

bool IsAgent(std::string_view command_line) {
  static const absl::NoDestructor<RE2> kAgent(
      // Its name, a native install that runs by its version, and npm's.
      R"(^(?:\S*/)?(?:claude|opencode(?:\.exe)?|agy)(?: |$)|)"
      R"(^\S*/claude/versions/[^ /]+(?: |$)|)"
      R"(claude-code/cli\.js)");
  return RE2::PartialMatch(command_line, *kAgent);
}

std::string LaneOf(std::string_view directory) {
  static const absl::NoDestructor<RE2> kLane(
      R"(/lanes/(lane-[0-9]+)(?:\.gate)?(?:/|$))");
  std::string lane;
  RE2::PartialMatch(directory, *kLane, &lane);
  return lane;
}

bool IsUnder(std::string_view path, std::string_view directory) {
  return absl::ConsumePrefix(&path, directory) &&
         (path.empty() || path.starts_with('/'));
}

ProcessTable::ProcessTable(ProcessTableOptions options)
    : options_(std::move(options)) {}

ProcessTable ProcessTable::OfThisProcess() {
  return ProcessTable({.self = syscalls::getpid(), .user = syscalls::getuid()});
}

std::string ProcessTable::PathOf(pid_t pid, std::string_view name) const {
  return absl::StrCat(options_.root, "/", pid, "/", name);
}

absl::StatusOr<std::optional<std::string>> ProcessTable::ReadFile(
    pid_t pid, std::string_view name) const {
  absl::StatusOr<std::string> text = ReadProcFile(PathOf(pid, name));
  // ENOENT, and ESRCH from a file that was open as the process ended.
  if (absl::IsNotFound(text.status())) return std::nullopt;
  RETURN_IF_ERROR(text.status());
  return *std::move(text);
}

absl::StatusOr<std::optional<ProcessTable::Entry>> ProcessTable::Read(
    pid_t pid) const {
  ASSIGN_OR_RETURN(std::optional<std::string> text, ReadFile(pid, "stat"));
  if (!text.has_value()) return std::nullopt;
  // `PID (NAME) STATE PPID PGRP SESSION ...`, where NAME may hold anything.
  static const absl::NoDestructor<RE2> kFields(
      R"((?s).*\)\s+\S+\s+(\d+)\s+-?\d+\s+(\d+)\s.*)");
  Entry entry;
  if (!RE2::FullMatch(*text, *kFields, &entry.parent, &entry.session)) {
    return InternalErrorBuilder() << PathOf(pid, "stat") << " is garbled";
  }
  return entry;
}

absl::StatusOr<std::string> ProcessTable::Directory(pid_t pid) const {
  ASSIGN_OR_RETURN(std::string directory,
                   syscalls::readlink(PathOf(pid, "cwd")));
  return std::string(absl::StripSuffix(directory, " (deleted)"));
}

absl::StatusOr<std::optional<std::string>> ProcessTable::CommandLine(
    pid_t pid) const {
  ASSIGN_OR_RETURN(std::optional<std::string> raw, ReadFile(pid, "cmdline"));
  if (!raw.has_value()) return std::nullopt;
  std::string line = LineOfWords(*raw);
  if (!line.empty()) return line;
  ASSIGN_OR_RETURN(std::optional<std::string> name, ReadFile(pid, "comm"));
  return LineOfWords(name.value_or(""));
}

absl::StatusOr<std::string> ProcessTable::Name(pid_t pid) const {
  ASSIGN_OR_RETURN(std::optional<std::string> name, ReadFile(pid, "comm"));
  return LineOfWords(name.value_or("?"));
}

absl::StatusOr<std::vector<pid_t>> ProcessTable::Ancestors(pid_t pid) const {
  std::vector<pid_t> ancestors;
  while (ancestors.size() < kMostAncestors) {
    ASSIGN_OR_RETURN(std::optional<Entry> entry, Read(pid));
    if (!entry.has_value() || entry->parent <= 0 ||
        absl::c_linear_search(ancestors, entry->parent)) {
      break;
    }
    pid = entry->parent;
    ancestors.push_back(pid);
  }
  return ancestors;
}

absl::StatusOr<bool> ProcessTable::RunsAgent(pid_t pid) const {
  ASSIGN_OR_RETURN(std::optional<std::string> line, CommandLine(pid));
  return line.has_value() && IsAgent(*line);
}

absl::StatusOr<std::optional<pid_t>> ProcessTable::AgentAbove(pid_t pid) const {
  ASSIGN_OR_RETURN(std::vector<pid_t> ancestors, Ancestors(pid));
  for (pid_t ancestor : ancestors) {
    ASSIGN_OR_RETURN(bool is_agent, RunsAgent(ancestor));
    if (is_agent) return ancestor;
  }
  return std::nullopt;
}

absl::StatusOr<ProcessTable::Caller> ProcessTable::FindCaller() const {
  ASSIGN_OR_RETURN(std::optional<Entry> self, Read(options_.self));
  if (!self.has_value()) {
    return InternalErrorBuilder() << "the hook's own entry is gone";
  }
  ASSIGN_OR_RETURN(std::optional<pid_t> agent, AgentAbove(options_.self));
  pid_t top = agent.value_or(self->parent);
  ASSIGN_OR_RETURN(std::optional<Entry> entry, Read(top));
  bool leads = entry.has_value() && entry->session == top;
  if (agent.has_value()) {
    return Caller{.session = leads ? agent : std::nullopt, .top = agent};
  }
  if (!entry.has_value() || leads) return Caller{};
  return Caller{.top = top};
}

std::string ProcessTable::LaunchingSession(pid_t pid) const {
  absl::StatusOr<std::optional<std::string>> environment =
      ReadFile(pid, "environ");
  if (!environment.ok() || !environment->has_value()) return "";
  for (std::string_view variable : absl::StrSplit(**environment, '\0')) {
    if (absl::ConsumePrefix(&variable, "CLAUDE_CODE_SESSION_ID=")) {
      return std::string(variable);
    }
  }
  return "";
}

absl::StatusOr<bool> ProcessTable::IsCallers(pid_t pid) const {
  ASSIGN_OR_RETURN(std::optional<Entry> entry, Read(pid));
  if (!entry.has_value()) return true;
  std::string session = LaunchingSession(options_.self);
  if (!session.empty() && LaunchingSession(pid) == session) return true;
  ASSIGN_OR_RETURN(Caller caller, FindCaller());
  if (pid == caller.top) return true;
  ASSIGN_OR_RETURN(std::optional<pid_t> agent, AgentAbove(pid));
  if (agent.has_value() && agent != caller.top) return false;
  if (entry->session == caller.session) return true;
  if (!caller.top.has_value()) return false;
  ASSIGN_OR_RETURN(std::vector<pid_t> ancestors, Ancestors(pid));
  return absl::c_linear_search(ancestors, *caller.top);
}

absl::StatusOr<std::string> ProcessTable::OwningDirectory(
    pid_t pid, std::string_view repository) const {
  ASSIGN_OR_RETURN(std::string own, Directory(pid));
  if (!LaneOf(own).empty() ||
      (!repository.empty() && IsUnder(own, repository))) {
    return own;
  }
  ASSIGN_OR_RETURN(std::vector<pid_t> ancestors, Ancestors(pid));
  for (pid_t ancestor : ancestors) {
    absl::StatusOr<std::string> above = Directory(ancestor);
    if (above.ok() && !LaneOf(*above).empty()) return above;
  }
  return own;
}

absl::StatusOr<bool> ProcessTable::IsUsers(pid_t pid) const {
  ASSIGN_OR_RETURN(struct stat entry, syscalls::stat(PathOf(pid, "")));
  return entry.st_uid == options_.user;
}

absl::StatusOr<std::vector<pid_t>> ProcessTable::All() const {
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListNames(options_.root));
  std::vector<pid_t> pids;
  for (const std::string &name : names) {
    pid_t pid = 0;
    if (absl::SimpleAtoi(name, &pid)) pids.push_back(pid);
  }
  absl::c_sort(pids);
  return pids;
}

// An agent's own directory may be another: a worker of the main checkout's
// agent stays there, and its shells enter the lane.
absl::StatusOr<bool> ProcessTable::HasLiveAgent(std::string_view lane) const {
  ASSIGN_OR_RETURN(std::vector<pid_t> all, All());
  for (pid_t pid : all) {
    absl::StatusOr<bool> is_users = IsUsers(pid);
    if (absl::IsNotFound(is_users.status())) continue;  // it has ended
    RETURN_IF_ERROR(is_users.status());
    if (!*is_users) continue;
    absl::StatusOr<std::string> directory = Directory(pid);
    if (!directory.ok()) {
      ASSIGN_OR_RETURN(std::optional<Entry> entry, Read(pid));
      if (!entry.has_value()) continue;  // it has ended meanwhile
      return directory.status();
    }
    if (LaneOf(*directory) != lane) continue;
    ASSIGN_OR_RETURN(bool is_agent, RunsAgent(pid));
    ASSIGN_OR_RETURN(std::optional<pid_t> above, AgentAbove(pid));
    if (is_agent || above.has_value()) return true;
  }
  return false;
}

absl::StatusOr<std::optional<std::string>> ProcessTable::WhyLeft(
    pid_t pid, const Entry &entry) const {
  ASSIGN_OR_RETURN(std::optional<Entry> leader, Read(entry.session));
  if (entry.session != pid && !leader.has_value()) {
    return absl::StrCat("its session leader ", entry.session, " is gone");
  }
  if (entry.parent == kInit) return "it was reparented to init";
  ASSIGN_OR_RETURN(std::string parent, Name(entry.parent));
  if (parent != "systemd" && parent != "init") return std::nullopt;
  return absl::StrCat("it was reparented to a subreaper (", parent, " ",
                      entry.parent, ")");
}

absl::StatusOr<std::optional<std::string>> ProcessTable::WhyOrphan(
    pid_t pid, std::string_view directory) const {
  std::string lane = LaneOf(directory);
  ASSIGN_OR_RETURN(std::optional<Entry> entry, Read(pid));
  if (!entry.has_value() || lane.empty()) return std::nullopt;
  ASSIGN_OR_RETURN(bool is_users, IsUsers(pid));
  if (!is_users) return std::nullopt;
  ASSIGN_OR_RETURN(std::optional<std::string> why, WhyLeft(pid, *entry));
  if (!why.has_value()) return std::nullopt;
  ASSIGN_OR_RETURN(std::vector<pid_t> related, Ancestors(pid));
  related.push_back(pid);
  ASSIGN_OR_RETURN(std::vector<pid_t> all, All());
  for (pid_t other : all) {
    ASSIGN_OR_RETURN(std::optional<Entry> member, Read(other));
    if (member.has_value() && member->session == entry->session) {
      related.push_back(other);
    }
  }
  for (pid_t other : related) {
    ASSIGN_OR_RETURN(bool is_agent, RunsAgent(other));
    if (is_agent) return std::nullopt;
  }
  // The shell of each command leads a session of its own, so a run in the
  // background outlives it: it is not abandoned while its lane has an agent.
  ASSIGN_OR_RETURN(bool has_agent, HasLiveAgent(lane));
  if (has_agent) return std::nullopt;
  return why;
}

absl::StatusOr<std::vector<pid_t>> ProcessTable::Matching(
    const ProcessPattern &pattern) const {
  RE2::Options options;
  options.set_log_errors(false);
  options.set_case_sensitive(!pattern.ignores_case);
  RE2 expression(pattern.pattern, options);
  if (!expression.ok()) {
    return InvalidArgumentErrorBuilder() << expression.error();
  }
  ASSIGN_OR_RETURN(std::vector<pid_t> all, All());
  std::vector<pid_t> found;
  for (pid_t pid : all) {
    if (pid == options_.self) continue;
    ASSIGN_OR_RETURN(std::optional<std::string> raw,
                     ReadFile(pid, pattern.full ? "cmdline" : "comm"));
    if (!raw.has_value()) continue;
    std::string text = LineOfWords(*raw);
    if (pattern.exact ? RE2::FullMatch(text, expression)
                      : RE2::PartialMatch(text, expression)) {
      found.push_back(pid);
    }
  }
  return found;
}

}  // namespace dcfs
