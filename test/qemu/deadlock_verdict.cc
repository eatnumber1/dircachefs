// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/deadlock_verdict.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"

namespace dcfs {
namespace {

// The keys of a task line, `pid=72 name=sh waits=pause`.
constexpr std::string_view kPidKey = "pid=";
constexpr std::string_view kNameKey = " name=";
constexpr std::string_view kWaitsKey = " waits=";

}  // namespace

std::optional<DeadlockedTask> ParseDeadlockTask(std::string_view line) {
  if (!absl::StartsWith(line, kDeadlockTaskPrefix)) {
    return std::nullopt;
  }
  line.remove_prefix(kDeadlockTaskPrefix.size());
  size_t name = line.find(kNameKey);
  size_t waits = line.rfind(kWaitsKey);
  if (!absl::StartsWith(line, kPidKey) || name == std::string_view::npos ||
      waits == std::string_view::npos || waits < name) {
    return std::nullopt;
  }
  DeadlockedTask task;
  task.pid = std::string(line.substr(kPidKey.size(), name - kPidKey.size()));
  task.name = std::string(
      line.substr(name + kNameKey.size(), waits - name - kNameKey.size()));
  task.wait = std::string(line.substr(waits + kWaitsKey.size()));
  return task;
}

std::optional<std::vector<DeadlockedTask>> DeadlockInLog(std::string_view log) {
  std::vector<DeadlockedTask> tasks;
  bool seen = false;
  for (std::string_view line : absl::StrSplit(log, '\n')) {
    line = absl::StripSuffix(line, "\r");
    if (!seen) {
      seen = line == kDeadlockHeader;
      continue;
    }
    if (!absl::StartsWith(line, kDeadlockTaskPrefix)) {
      break;
    }
    std::optional<DeadlockedTask> task = ParseDeadlockTask(line);
    if (!task.has_value()) return std::nullopt;
    tasks.push_back(*task);
  }
  if (!seen || tasks.empty()) return std::nullopt;
  return tasks;
}

std::string DeadlockVerdictText(const std::vector<DeadlockedTask> &tasks) {
  std::vector<std::string> named;
  named.reserve(tasks.size());
  for (const DeadlockedTask &task : tasks) {
    named.push_back(
        absl::StrCat(task.name, " (pid ", task.pid, ", ", task.wait, ")"));
  }
  return absl::StrCat(
      "deadlock: every task of the test waits with no timeout and nothing is "
      "in flight (no disk request, no FUSE request, no timer), so nothing can "
      "wake one: ",
      absl::StrJoin(named, ", "),
      "; a test that has to wait for ever on purpose ends by an event of its "
      "own, not by being left waiting");
}

std::optional<size_t> DeadlockKeepBytes(std::string_view log) {
  size_t offset = 0;
  bool header_seen = false;
  while (offset < log.size()) {
    size_t newline = log.find('\n', offset);
    if (newline == std::string_view::npos) {
      return std::nullopt;  // no whole line
    }
    std::string_view line =
        absl::StripSuffix(log.substr(offset, newline - offset), "\r");
    offset = newline + 1;
    if (!header_seen) {
      header_seen = line == kDeadlockHeader;
    } else if (line == kTestFailedLine) {
      return offset;
    } else if (!absl::StartsWith(line, kDeadlockTaskPrefix)) {
      return std::nullopt;
    }
  }
  return std::nullopt;
}

}  // namespace dcfs
