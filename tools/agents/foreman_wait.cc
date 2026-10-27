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
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "google/protobuf/json/json.h"
#include "google/protobuf/struct.pb.h"
#include "tools/agents/foreman_children.h"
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

// What owner.pid holds, as the launcher writes it: the owner's pid and its
// start time (proc_pid_stat(5) field 22), which a recycled pid does not share.
struct OwnerRecord {
  pid_t pid = 0;
  std::string start_ticks;
};

// The owner the file names; none while the file does not exist (the launcher
// writes it after the fork). A file that exists without both fields is
// corrupt: the launcher renames it into place whole.
absl::StatusOr<std::optional<OwnerRecord>> ReadOwnerRecord(
    std::string_view run_dir) {
  std::string pid_path = absl::StrCat(run_dir, "/", kOwnerPidFile);
  absl::StatusOr<FileDescriptor> fd = syscalls::open(pid_path, O_RDONLY);
  if (absl::IsNotFound(fd.status())) {
    return std::nullopt;
  }
  RETURN_IF_ERROR(fd.status());
  std::array<char, kPidBufferSize> buf{};
  ASSIGN_OR_RETURN(ssize_t n, backing::Read(*fd, buf.data(), buf.size() - 1));
  std::string_view text = absl::StripAsciiWhitespace(
      std::string_view(buf.data(), static_cast<size_t>(n)));
  std::vector<std::string_view> fields = absl::StrSplit(text, ' ');
  OwnerRecord record;
  if (fields.size() != 2 || !absl::SimpleAtoi(fields[0], &record.pid) ||
      record.pid <= 0 || fields[1].empty()) {
    return absl::DataLossError(
        absl::StrCat("malformed owner pid in ", pid_path, ": ", text));
  }
  record.start_ticks = std::string(fields[1]);
  return record;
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

// read(2) of an inotify descriptor that poll(2) reported readable does not
// block; inotify(7) lists EINVAL for a buffer too small for one event, which
// kInotifyBuffer is not, so a failure here is not expected and ends the wait
// rather than spinning on a descriptor that stays readable.
absl::Status DrainInotify(const FileDescriptor &inotify) {
  std::array<char, kInotifyBuffer> events{};
  return backing::Read(inotify, events.data(), events.size()).status();
}

// The owner as the wait follows it: its pidfd while it is not known to be gone.
struct Owner {
  FileDescriptor pidfd;
  bool dead = false;
};

// The pidfd of the owner the run directory names: invalid while the file is
// not there yet, and `dead` when the process is gone or the pid now belongs to
// another process. The start time is compared after pidfd_open(2), which holds
// the process: the pid cannot be recycled under it.
absl::StatusOr<Owner> OpenOwner(std::string_view run_dir) {
  ASSIGN_OR_RETURN(std::optional<OwnerRecord> record, ReadOwnerRecord(run_dir));
  Owner owner;
  if (!record.has_value()) return owner;
  absl::StatusOr<FileDescriptor> opened = syscalls::pidfd_open(record->pid);
  if (absl::IsNotFound(opened.status())) {
    owner.dead = true;
    return owner;
  }
  RETURN_IF_ERROR(opened.status());
  absl::StatusOr<std::string> ticks = ProcessStartTicks(record->pid);
  if (absl::IsNotFound(ticks.status()) ||
      (ticks.ok() && *ticks != record->start_ticks)) {
    owner.dead = true;
    return owner;
  }
  RETURN_IF_ERROR(ticks.status());
  owner.pidfd = *std::move(opened);
  return owner;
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

// The launcher writes owner.pid after the fork: a wait that began before that
// follows the owner once the file appears in the run directory. Opens the
// pidfd if there is none yet; true when the owner is found gone.
absl::StatusOr<bool> FollowOwner(std::string_view run_dir,
                                 FileDescriptor &pidfd) {
  if (pidfd.valid()) return false;
  ASSIGN_OR_RETURN(Owner owner, OpenOwner(run_dir));
  pidfd = std::move(owner.pidfd);
  return owner.dead;
}

absl::StatusOr<WaitResult> EventLoop(std::string_view run_dir,
                                     const FileDescriptor &inotify,
                                     FileDescriptor pidfd,
                                     JournalWatcher &watcher) {
  while (true) {
    std::vector<syscalls::PollEntry> entries;
    entries.push_back({.fd = inotify, .events = POLLIN});
    if (pidfd.valid()) {
      entries.push_back({.fd = pidfd, .events = POLLIN});
    }

    RETURN_IF_ERROR(syscalls::poll(entries, absl::InfiniteDuration()).status());

    if (entries[0].revents != 0) {
      RETURN_IF_ERROR(DrainInotify(inotify));
      ASSIGN_OR_RETURN(bool owner_gone, FollowOwner(run_dir, pidfd));
      if (owner_gone) return CheckOwnerDead(watcher);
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
  // The run directory is watched for the creation of owner.pid, before it is
  // read: a creation after the read is an event.
  RETURN_IF_ERROR(syscalls::inotify_add_watch(inotify, options.run_dir,
                                              IN_CREATE | IN_MOVED_TO)
                      .status());
  ASSIGN_OR_RETURN(Owner owner, OpenOwner(options.run_dir));

  JournalWatcher watcher(journal_fd, options.until_state);

  ASSIGN_OR_RETURN(std::optional<std::string> immediate,
                   watcher.ReadAvailable());
  if (immediate.has_value()) {
    return WaitResult{.outcome = *std::move(immediate)};
  }
  if (owner.dead) {
    return absl::InternalError(absl::StrCat(
        "the run owner exited without recording completion (last "
        "recorded action: ",
        watcher.last_action().empty() ? "none" : watcher.last_action(), ")"));
  }

  return EventLoop(options.run_dir, inotify, std::move(owner.pidfd), watcher);
}

}  // namespace dcfs::foreman
