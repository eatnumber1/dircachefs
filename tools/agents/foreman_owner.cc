// SPDX-License-Identifier: MIT
#include "tools/agents/foreman_owner.h"

#include <fcntl.h>
// include-cleaner looks for the W* macros in <stdlib.h>, not <cstdlib>, and
// for POLLIN in <sys/poll.h>.
// NOLINTBEGIN(modernize-deprecated-headers): the macros are defined there.
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/inotify.h>
#include <sys/poll.h>
#include <sys/types.h>
// NOLINTEND(modernize-deprecated-headers)
#include <linux/limits.h>  // NAME_MAX
#include <unistd.h>

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/time/time.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "tools/agents/foreman.pb.h"
#include "tools/agents/foreman_children.h"
#include "tools/agents/foreman_claim.h"
#include "tools/agents/foreman_journal.h"

namespace dcfs::foreman {
namespace {

// The roles of formal/foreman.tla (Roles).
constexpr std::string_view kWorker = "worker";
constexpr std::string_view kReviewer = "reviewer";

// The mode of the logs: rw-r--r--, as the other files of a run.
constexpr mode_t kLogMode = 0644;

// Room for one inotify event with the longest name it can carry: inotify(7)
// gives sizeof(struct inotify_event) + NAME_MAX + 1 as the buffer that always
// holds one.
constexpr size_t kInotifyBuffer = sizeof(struct inotify_event) + NAME_MAX + 1;

// The exit status of a child that could not be executed, as a shell gives it.
constexpr int kNotExecutable = 127;

// Points standard input at /dev/null and standard output and error at `log`,
// for a process that has no terminal to write to.
absl::Status RedirectStdio(std::string_view log) {
  ASSIGN_OR_RETURN(FileDescriptor null, syscalls::open("/dev/null", O_RDONLY));
  ASSIGN_OR_RETURN(
      FileDescriptor out,
      syscalls::open(log, O_WRONLY | O_CREAT | O_APPEND, kLogMode));
  RETURN_IF_ERROR(syscalls::dup2(null, STDIN_FILENO));
  RETURN_IF_ERROR(syscalls::dup2(out, STDOUT_FILENO));
  return syscalls::dup2(out, STDERR_FILENO);
}

// Keeps the first error of a sequence that goes on after one.
void Absorb(absl::Status &first, absl::Status next) {
  if (first.ok()) first = std::move(next);
}

struct LiveChild {
  std::string role;
  pid_t pid;
  // Polls readable once the child has exited. The child's pid cannot be
  // recycled while the child is unreaped, so it names the child until the
  // waitid(2) of Reap.
  FileDescriptor pidfd;
  // The child's place in the table.
  int table_index;
};

class Owner {
 public:
  Owner(const LaunchSpec &launch, std::string run_dir, Journal journal,
        WaitFn wait)
      : launch_(launch),
        run_dir_(std::move(run_dir)),
        journal_(std::move(journal)),
        wait_(wait) {}

  // Runs the run to its end. When a step fails it stops what it started
  // before it returns the error: the owner never ends with a recorded child
  // alive (NoOrphans).
  absl::Status Run() {
    absl::Status status = Lifecycle();
    if (!status.ok()) Absorb(status, StopAll());
    return status;
  }

 private:
  absl::Status Lifecycle() {
    RETURN_IF_ERROR(journal_.Record({.action = "admit"}));
    ASSIGN_OR_RETURN(inotify_, syscalls::inotify_init1(0));
    // The watch comes before the first look for the stop file, so a request
    // cannot fall between the two.
    RETURN_IF_ERROR(syscalls::inotify_add_watch(inotify_, ControlDir(),
                                                IN_CREATE | IN_MOVED_TO)
                        .status());
    for (const auto &[role, command] :
         {std::pair<std::string_view, const std::string &>(
              kWorker, launch_.worker_command()),
          std::pair<std::string_view, const std::string &>(
              kReviewer, launch_.reviewer_command())}) {
      ASSIGN_OR_RETURN(bool stop, StopRequested());
      if (stop) return StopAll();
      RETURN_IF_ERROR(Start(role, command));
      RETURN_IF_ERROR(Wait());
      // Wait returns with a child alive only for a stop request.
      if (!live_.empty()) return StopAll();
    }
    RETURN_IF_ERROR(journal_.Record({.action = "complete"}));
    return journal_.Record({.action = "release"});
  }

  std::string ControlDir() const {
    return absl::StrCat(run_dir_, "/", kControlDir);
  }

  absl::StatusOr<bool> StopRequested() const {
    absl::StatusOr<struct stat> found =
        syscalls::stat(absl::StrCat(ControlDir(), "/", kStopFile));
    if (found.ok()) return true;
    if (absl::IsNotFound(found.status())) return false;
    return found.status();
  }

  absl::Status SaveTable() {
    return WriteChildTable(absl::StrCat(run_dir_, "/", kChildrenFile), table_);
  }

  // Reserve, then Spawn (formal/foreman.tla): the child is in the journal and
  // the table before it exists, and its pid and start time follow it.
  absl::Status Start(std::string_view role, const std::string &command) {
    RETURN_IF_ERROR(
        journal_.Record({.action = "reserve", .role = std::string(role)}));
    Child &entry = *table_.add_children();
    entry.set_role(std::string(role));
    entry.set_state("reserved");
    int index = table_.children_size() - 1;
    RETURN_IF_ERROR(SaveTable());

    std::vector<std::string> argv = {"sh", "-c", command};
    std::string log = absl::StrCat(run_dir_, "/", role, ".log");
    ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
    if (pid == 0) {
      // The child: its own session and process group, so that a stop reaches
      // what it starts (the owner signals the group), then the program.
      if (syscalls::setsid().ok() && RedirectStdio(log).ok()) {
        syscalls::execv("/bin/sh", argv).IgnoreError();
      }
      syscalls::_exit(kNotExecutable);
    }
    absl::Status recorded = RecordSpawned(role, pid, index);
    if (!recorded.ok()) {
      // The child exists but is not live_ yet, so StopAll could not reach it:
      // it is killed and reaped here, before the error leaves Start.
      Absorb(recorded, Discard(pid, index));
      return recorded;
    }
    return journal_.Record(
        {.action = "spawn", .role = std::string(role), .pid = pid});
  }

  // The part of Spawn that can fail after the fork: the child's start time,
  // its pidfd and its place in the table, then in live_.
  absl::Status RecordSpawned(std::string_view role, pid_t pid, int index) {
    ASSIGN_OR_RETURN(std::string ticks, ProcessStartTicks(pid));
    ASSIGN_OR_RETURN(FileDescriptor pidfd, syscalls::pidfd_open(pid));
    Child &spawned = *table_.mutable_children(index);
    spawned.set_pid(pid);
    spawned.set_start_ticks(ticks);
    spawned.set_state("running");
    RETURN_IF_ERROR(SaveTable());
    live_.push_back({.role = std::string(role),
                     .pid = pid,
                     .pidfd = std::move(pidfd),
                     .table_index = index});
    return absl::OkStatus();
  }

  // Kills and reaps a child that never became live: SIGKILL cannot be
  // ignored, so the blocking waitid ends.
  absl::Status Discard(pid_t pid, int index) {
    absl::Status status = SignalGroup(pid, SIGKILL);
    Absorb(status, wait_(pid, WEXITED).status());
    table_.mutable_children(index)->set_state("exited");
    Absorb(status, SaveTable());
    return status;
  }

  // Blocks until every live child has exited, or a stop is requested. The
  // poll has no timeout: a child's exit and a request are the only events.
  absl::Status Wait() {
    while (!live_.empty()) {
      std::vector<syscalls::PollEntry> entries;
      entries.push_back({.fd = inotify_, .events = POLLIN});
      for (const LiveChild &child : live_) {
        entries.push_back({.fd = child.pidfd, .events = POLLIN});
      }
      RETURN_IF_ERROR(
          syscalls::poll(entries, absl::InfiniteDuration()).status());
      // Exits first: a child that has exited is recorded before a stop that
      // came after it.
      for (size_t i = live_.size(); i > 0; --i) {
        if (entries[i].revents != 0) {
          RETURN_IF_ERROR(Reap(i - 1));
        }
      }
      if (entries[0].revents != 0) {
        std::array<char, kInotifyBuffer> events{};
        RETURN_IF_ERROR(
            backing::Read(inotify_, events.data(), events.size()).status());
        ASSIGN_OR_RETURN(bool stop, StopRequested());
        if (stop) return absl::OkStatus();
      }
    }
    return absl::OkStatus();
  }

  // ChildExit: the child has exited (its pidfd said so); reaping it records
  // the exit. The child leaves live_ even when the reap fails: a pidfd stays
  // readable, so a child kept for another poll would be found exited for
  // ever. The failure is returned after the exit is recorded.
  absl::Status Reap(size_t index) {
    LiveChild &child = live_[index];
    absl::Status status = wait_(child.pid, WEXITED).status();
    table_.mutable_children(child.table_index)->set_state("exited");
    std::string role = child.role;
    pid_t pid = child.pid;
    live_.erase(live_.begin() + static_cast<std::ptrdiff_t>(index));
    Absorb(status,
           journal_.Record({.action = "exit", .role = role, .pid = pid}));
    Absorb(status, SaveTable());
    return status;
  }

  // RequestStop, Signal, ChildExit, EndStop, Release: only the live children
  // this run recorded are signaled, each once (StopExact), and the owner
  // waits for them all. The sequence goes on after a failed record, so that
  // no recorded child is left alive; the first error is returned.
  absl::Status StopAll() {
    // Run stops again when Lifecycle's stop returned an error; the first
    // stop has already ended the run.
    if (stopped_) return absl::OkStatus();
    stopped_ = true;
    absl::Status first = journal_.Record({.action = "stop"});
    for (const LiveChild &child : live_) {
      Absorb(first,
             journal_.Record(
                 {.action = "signal", .role = child.role, .pid = child.pid}));
      Absorb(first, SignalGroup(child.pid, SIGTERM));
    }
    while (!live_.empty()) {
      std::vector<syscalls::PollEntry> entries;
      entries.reserve(live_.size());
      for (const LiveChild &child : live_) {
        entries.push_back({.fd = child.pidfd, .events = POLLIN});
      }
      absl::StatusOr<int> ready =
          syscalls::poll(entries, absl::InfiniteDuration());
      if (!ready.ok()) {
        // poll(2), ERRORS: EINVAL when nfds exceeds RLIMIT_NOFILE, which
        // another process can lower under the open pidfds (prlimit(2); the
        // test drives it). ENOMEM, the kernel failing to allocate, is
        // reachable only in principle: no test makes it happen without a
        // test-only seam, so this branch is the same for any failure. EINTR
        // needs a signal handler and the owner installs none; EFAULT needs a
        // bad array, and `entries` is not one. The children were signaled, so
        // the owner waits for the last one in waitid(2), which needs no
        // descriptor and no memory of the owner's, and polls again for the
        // rest: an owner must not end with a recorded child alive (NoOrphans).
        Absorb(first, ready.status());
        Absorb(first, Reap(live_.size() - 1));
        continue;
      }
      for (size_t i = live_.size(); i > 0; --i) {
        if (entries[i - 1].revents != 0) {
          Absorb(first, Reap(i - 1));
        }
      }
    }
    Absorb(first, journal_.Record({.action = "stopped"}));
    Absorb(first, journal_.Record({.action = "release"}));
    return first;
  }

  // `sig` to the child's process group, which the child made with setsid
  // (its pgid is its pid). The group does not exist yet when the stop comes
  // before the child ran its setsid: then the child itself is signaled, and
  // it dies before it execs.
  static absl::Status SignalGroup(pid_t pid, int sig) {
    if (pid <= 1) {
      return InternalErrorBuilder() << "no child has pid " << pid;
    }
    absl::Status group = syscalls::kill(-pid, sig);
    if (absl::IsNotFound(group)) return syscalls::kill(pid, sig);
    return group;
  }

  const LaunchSpec &launch_;
  std::string run_dir_;
  Journal journal_;
  WaitFn wait_;
  FileDescriptor inotify_;
  ChildTable table_;
  std::vector<LiveChild> live_;
  bool stopped_ = false;
};

}  // namespace

absl::Status RunOwner(const LaunchSpec &launch, std::string_view run_dir,
                      Journal journal, WaitFn wait) {
  Owner owner(launch, std::string(run_dir), std::move(journal), wait);
  return owner.Run();
}

int RunOwnerProcess(const LaunchSpec &launch, std::string_view run_dir,
                    Claim claim) {
  // The claim is the open file description this process inherited: held until
  // the process ends, however it ends.
  Claim held = std::move(claim);
  if (!syscalls::setsid().ok() ||
      !RedirectStdio(absl::StrCat(run_dir, "/", kOwnerLog)).ok()) {
    return 1;
  }
  absl::StatusOr<Journal> journal = Journal::OpenFile(
      absl::StrCat(run_dir, "/", kJournalFile), Journal::Open::kExisting);
  if (!journal.ok()) {
    absl::FPrintF(stderr, "foreman: the journal: %s\n",
                  journal.status().ToString());
    return 1;
  }
  absl::Status status =
      RunOwner(launch, run_dir, *std::move(journal), syscalls::waitid);
  if (!status.ok()) {
    absl::FPrintF(stderr, "foreman: the run failed: %s\n", status.ToString());
    return 1;
  }
  return 0;
}

}  // namespace dcfs::foreman
