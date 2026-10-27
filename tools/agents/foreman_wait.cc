// SPDX-License-Identifier: MIT
#include "tools/agents/foreman_wait.h"

#include <fcntl.h>
#include <linux/limits.h>  // NAME_MAX
// include-cleaner looks for POLLIN in <sys/poll.h>.
// NOLINTBEGIN(modernize-deprecated-headers): poll.h / sys/poll.h defines
// POLLIN.
#include <poll.h>
#include <sys/inotify.h>
#include <sys/poll.h>
#include <sys/types.h>
// NOLINTEND(modernize-deprecated-headers)

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "google/protobuf/json/json.h"
#include "google/protobuf/struct.pb.h"
#include "tools/agents/foreman_owner.h"

namespace dcfs::foreman {
namespace {

// Room for one inotify event: inotify(7) gives
// sizeof(struct inotify_event) + NAME_MAX + 1 as the buffer that always holds
// one event.
constexpr size_t kInotifyBuffer = sizeof(struct inotify_event) + NAME_MAX + 1;

// Size of the buffer used for reading journal increments.
constexpr size_t kReadChunk = 4096;

// Sized to hold the ASCII representation of any pid_t plus a trailing newline.
constexpr size_t kPidBufferSize = 64;

absl::StatusOr<std::optional<pid_t>> ReadOwnerPid(std::string_view run_dir) {
  std::string pid_path = absl::StrCat(run_dir, "/", kOwnerPidFile);
  absl::StatusOr<FileDescriptor> fd = syscalls::open(pid_path, O_RDONLY);
  if (absl::IsNotFound(fd.status())) {
    return std::nullopt;
  }
  RETURN_IF_ERROR(fd.status());
  std::array<char, kPidBufferSize> buf{};
  ASSIGN_OR_RETURN(ssize_t n, backing::Read(*fd, buf.data(), buf.size() - 1));
  if (n <= 0) return std::nullopt;
  buf[static_cast<size_t>(n)] = '\0';
  pid_t pid = 0;
  std::string_view text = absl::StripAsciiWhitespace(buf.data());
  if (!absl::SimpleAtoi(text, &pid) || pid <= 0) {
    return absl::InvalidArgumentError(
        absl::StrCat("malformed owner pid in ", pid_path, ": ", text));
  }
  return pid;
}

class JournalWatcher {
 public:
  JournalWatcher(const FileDescriptor &journal_fd, std::string_view until_state)
      : journal_fd_(journal_fd), until_state_(until_state) {}

  absl::StatusOr<std::optional<std::string>> ReadAvailable() {
    std::array<char, kReadChunk> chunk{};
    while (true) {
      ASSIGN_OR_RETURN(ssize_t n,
                       backing::Read(journal_fd_, chunk.data(), chunk.size()));
      if (n == 0) break;
      pending_.append(chunk.data(), static_cast<size_t>(n));
    }
    return ProcessLines();
  }

  const std::string &last_action() const { return last_action_; }

 private:
  std::optional<std::string> CheckAction(
      const google::protobuf::ListValue &array) {
    if (array.values_size() < 1) return std::nullopt;
    std::string action = array.values(0).string_value();
    last_action_ = action;
    if (!until_state_.empty()) {
      if (action == until_state_) return action;
      if (array.values_size() > 2 &&
          array.values(2).string_value() == until_state_) {
        return action;
      }
    }
    if (action == "complete" || action == "stopped" || action == "refuse") {
      return action;
    }
    return std::nullopt;
  }

  absl::StatusOr<std::optional<std::string>> ProcessLines() {
    while (true) {
      size_t newline = pending_.find('\n');
      if (newline == std::string::npos) break;
      std::string line = pending_.substr(0, newline);
      pending_.erase(0, newline + 1);
      if (line.empty()) continue;
      google::protobuf::ListValue array;
      if (!google::protobuf::json::JsonStringToMessage(line, &array).ok()) {
        continue;
      }
      std::optional<std::string> outcome = CheckAction(array);
      if (outcome.has_value()) return outcome;
    }
    return std::nullopt;
  }

  const FileDescriptor &journal_fd_;
  std::string until_state_;
  std::string pending_;
  std::string last_action_;
};

void DrainInotify(const FileDescriptor &inotify) {
  std::array<char, kInotifyBuffer> events{};
  backing::Read(inotify, events.data(), events.size()).IgnoreError();
}

absl::StatusOr<std::pair<FileDescriptor, bool>> OpenOwner(
    std::string_view run_dir) {
  ASSIGN_OR_RETURN(std::optional<pid_t> owner_pid, ReadOwnerPid(run_dir));
  FileDescriptor pidfd;
  if (!owner_pid.has_value()) {
    return std::make_pair(std::move(pidfd), false);
  }
  absl::StatusOr<FileDescriptor> opened = syscalls::pidfd_open(*owner_pid);
  if (opened.ok()) {
    return std::make_pair(*std::move(opened), false);
  }
  if (absl::IsNotFound(opened.status())) {
    return std::make_pair(std::move(pidfd), true);
  }
  return opened.status();
}

absl::StatusOr<WaitResult> CheckOwnerDead(JournalWatcher &watcher) {
  ASSIGN_OR_RETURN(std::optional<std::string> outcome, watcher.ReadAvailable());
  if (outcome.has_value()) {
    return WaitResult{.outcome = *std::move(outcome)};
  }
  return absl::InternalError(absl::StrCat(
      "the run owner exited without recording completion (last "
      "recorded action: ",
      watcher.last_action().empty() ? "none" : watcher.last_action(), ")"));
}

absl::StatusOr<WaitResult> EventLoop(const FileDescriptor &inotify,
                                     const FileDescriptor &pidfd,
                                     JournalWatcher &watcher) {
  while (true) {
    std::vector<syscalls::PollEntry> entries;
    entries.push_back({.fd = inotify, .events = POLLIN});
    if (pidfd.valid()) {
      entries.push_back({.fd = pidfd, .events = POLLIN});
    }

    RETURN_IF_ERROR(syscalls::poll(entries, absl::InfiniteDuration()).status());

    if (entries[0].revents != 0) {
      DrainInotify(inotify);
      ASSIGN_OR_RETURN(std::optional<std::string> outcome,
                       watcher.ReadAvailable());
      if (outcome.has_value()) {
        return WaitResult{.outcome = *std::move(outcome)};
      }
    }

    if (entries.size() > 1 && entries[1].revents != 0) {
      return CheckOwnerDead(watcher);
    }
  }
}

}  // namespace

absl::StatusOr<WaitResult> WaitForRun(const WaitOptions &options) {
  std::string journal_path = absl::StrCat(options.run_dir, "/", kJournalFile);

  // inotify_init1(2): initialized before opening or reading the journal file so
  // no modification event can be missed between the read and the watch.
  ASSIGN_OR_RETURN(FileDescriptor inotify, syscalls::inotify_init1(0));
  // inotify_add_watch(2) on journal.jsonl with IN_MODIFY:
  // inotify(7) notes that watching a directory does not report IN_MODIFY for
  // writes to files inside it, so the watch must be on journal.jsonl itself.
  RETURN_IF_ERROR(
      syscalls::inotify_add_watch(inotify, journal_path, IN_MODIFY).status());

  ASSIGN_OR_RETURN(FileDescriptor journal_fd,
                   syscalls::open(journal_path, O_RDONLY));
  ASSIGN_OR_RETURN(auto owner_pair, OpenOwner(options.run_dir));
  auto &[pidfd, owner_dead] = owner_pair;

  JournalWatcher watcher(journal_fd, options.until_state);

  ASSIGN_OR_RETURN(std::optional<std::string> immediate,
                   watcher.ReadAvailable());
  if (immediate.has_value()) {
    return WaitResult{.outcome = *std::move(immediate)};
  }
  if (owner_dead) {
    return absl::InternalError(absl::StrCat(
        "the run owner exited without recording completion (last "
        "recorded action: ",
        watcher.last_action().empty() ? "none" : watcher.last_action(), ")"));
  }

  return EventLoop(inotify, pidfd, watcher);
}

}  // namespace dcfs::foreman
