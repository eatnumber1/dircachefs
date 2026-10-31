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
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "google/protobuf/json/json.h"
#include "tools/agents/foreman.pb.h"
#include "tools/agents/foreman_backend.h"
#include "tools/agents/foreman_backends.h"
#include "tools/agents/foreman_children.h"
#include "tools/agents/foreman_claim.h"
#include "tools/agents/foreman_io.h"
#include "tools/agents/foreman_journal.h"
#include "tools/agents/foreman_prompt.h"
#include "tools/agents/foreman_wrapup.h"
#include "tools/process_runner.h"

namespace dcfs::foreman {
namespace {

// The reviewer is the one role the owner names (the model's `reviewer`); the
// wrap-up (foreman_wrapup.h) knows which roles a mode runs.
constexpr std::string_view kReviewer = "reviewer";

// The mode of the logs: rw-r--r--, as the other files of a run.
constexpr mode_t kLogMode = 0644;

// Room for one inotify event with the longest name it can carry: inotify(7)
// gives sizeof(struct inotify_event) + NAME_MAX + 1 as the buffer that always
// holds one.
constexpr size_t kInotifyBuffer = sizeof(struct inotify_event) + NAME_MAX + 1;

// What a shell adds to the number of the signal that ended a child to make its
// exit status (bash(1), EXIT STATUS: "128+n").
constexpr int kSignalExitBase = 128;

// The exit status of a child that could not be executed, as a shell gives it.
constexpr int kNotExecutable = 127;

// Points standard input at the file `in` and standard output and error at
// `out` and `err`, for a process that has no terminal to talk to.
absl::Status RedirectStdio(std::string_view in, std::string_view out,
                           std::string_view err) {
  ASSIGN_OR_RETURN(FileDescriptor input, syscalls::open(in, O_RDONLY));
  ASSIGN_OR_RETURN(
      FileDescriptor output,
      syscalls::open(out, O_WRONLY | O_CREAT | O_APPEND, kLogMode));
  ASSIGN_OR_RETURN(
      FileDescriptor error,
      syscalls::open(err, O_WRONLY | O_CREAT | O_APPEND, kLogMode));
  RETURN_IF_ERROR(syscalls::dup2(input, STDIN_FILENO));
  RETURN_IF_ERROR(syscalls::dup2(output, STDOUT_FILENO));
  return syscalls::dup2(error, STDERR_FILENO);
}

// The environment variables of the calling process, as NAME=value: the
// NUL-separated entries of /proc/self/environ (proc_pid_environ(5): "the
// initial environment that was set when the currently executing program was
// started"), which the owner never changes: it is the launcher's.
absl::StatusOr<std::vector<std::string>> CurrentEnvironment() {
  ASSIGN_OR_RETURN(FileDescriptor file,
                   syscalls::open("/proc/self/environ", O_RDONLY));
  ASSIGN_OR_RETURN(std::string text, ReadAll(file));
  std::vector<std::string> environment;
  for (std::string_view entry : absl::StrSplit(text, '\0')) {
    if (!entry.empty()) environment.emplace_back(entry);
  }
  return environment;
}

// Replaces the environment of the calling process, a forked child that has
// not exec'ed yet, with `environment` (NAME=value each). execv(2) gives the
// new program the current environment, and execve(2) is not allowed here
// (tools/banned_symbols.txt).
void ReplaceEnvironment(const std::vector<std::string> &environment) {
  // NOLINTBEGIN(concurrency-mt-unsafe): the owner has one thread, and this is
  // the child of its fork: nothing else reads the environment.
  clearenv();
  for (const std::string &entry : environment) {
    size_t equals = entry.find('=');
    if (equals == std::string::npos) continue;
    setenv(entry.substr(0, equals).c_str(), entry.substr(equals + 1).c_str(),
           1);
  }
  // NOLINTEND(concurrency-mt-unsafe)
}

// The journal event of a turn that did not end as a turn should, or "" for
// one that did. The model has no such event: ForemanTrace.tla rejects a
// journal that has one (formal/README-foreman.md).
std::string_view TurnEvent(const TurnResult &result) {
  if (!result.ended_cleanly()) return "turn_failed";
  if (!result.job_complete()) return "no_job_complete";
  return "";
}

// Keeps the first error of a sequence that goes on after one.
void Absorb(absl::Status &first, absl::Status next) {
  if (first.ok()) first = std::move(next);
}

// The directories the programs of the wrap-up are found in: the PATH of the
// owner's environment, else the usual two.
std::string PathOf(const std::vector<std::string> &environment) {
  constexpr std::string_view kPrefix = "PATH=";
  for (const std::string &entry : environment) {
    if (entry.starts_with(kPrefix)) return entry.substr(kPrefix.size());
  }
  return "/usr/bin:/bin";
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
        WaitFn wait, std::vector<std::string> environment)
      : launch_(launch),
        run_dir_(std::move(run_dir)),
        journal_(std::move(journal)),
        wait_(wait),
        environment_(std::move(environment)),
        runner_(PathOf(environment_)),
        wrapup_(launch_, run_dir_, journal_, runner_) {}

  // Runs the run to its end. When a step fails it stops what it started
  // before it returns the error: the owner never ends with a recorded child
  // alive (NoOrphans).
  absl::Status Run() {
    absl::Status status = Lifecycle();
    if (!status.ok() && !ended_) Absorb(status, StopAll());
    // The paths that never reached End (a stop, a step that failed) give the
    // gate checkout back here, once every child is gone; End's call already
    // did on the others.
    Absorb(status, wrapup_.ReleaseGate());
    if (ended_ && wrapup_.Active()) wrapup_.RefreshDashboard();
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
    ASSIGN_OR_RETURN(backend_, MakeBackend(launch_));
    for (std::string_view role : wrapup_.Roles()) {
      ASSIGN_OR_RETURN(bool stop, StopRequested());
      if (stop) return StopAll();
      RETURN_IF_ERROR(Start(role, RequestFor(role)));
      RETURN_IF_ERROR(Wait());
      // Wait returns with a child alive only for a stop request.
      if (!live_.empty()) return StopAll();
      ASSIGN_OR_RETURN(TurnResult result, FinishTurn(role));
      ASSIGN_OR_RETURN(bool goes_on, wrapup_.TurnEnded(role, result));
      if (!goes_on) break;
    }
    return End();
  }

  // The run is over and every child reaped. A run that failed records no
  // complete and no release, as foreman.py's: the model has no failed end
  // (formal/README-foreman.md). A run without a mode writes nothing more. The
  // gate checkout of the history checks is given back first, whatever the
  // outcome (success, a failed check, a worker that failed).
  absl::Status End() {
    // Before the summary, which names a release that failed.
    RETURN_IF_ERROR(wrapup_.ReleaseGate());
    std::string error = wrapup_.error();
    if (error.empty()) RETURN_IF_ERROR(journal_.Record({.action = "complete"}));
    if (wrapup_.Active()) RETURN_IF_ERROR(wrapup_.Finish());
    ended_ = true;
    if (!error.empty()) return FailedPreconditionErrorBuilder() << error;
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

  // What a role is asked: the worker edits, the reviewer reads (the model's
  // `reviewer`; foreman.py runs reviews read-only). A shell role's prompt is
  // its command line.
  TurnRequest RequestFor(std::string_view role) const {
    bool reviewer = role == kReviewer;
    TurnRequest request;
    if (launch_.backend().empty()) {
      request.prompt =
          reviewer ? launch_.reviewer_command() : launch_.worker_command();
    } else if (reviewer) {
      request.prompt = launch_.reviewer_prompt();
    } else if (wrapup_.Active()) {
      request.prompt = WorkerPrompt(launch_.worker_prompt(), launch_.mode());
    } else {
      request.prompt = launch_.worker_prompt();
    }
    request.model = launch_.model();
    if (reviewer && !launch_.reviewer_model().empty()) {
      request.model = launch_.reviewer_model();
    }
    request.read_only = reviewer || launch_.mode() == RUN_MODE_READ_ONLY;
    request.directory = launch_.lane();
    request.environment = environment_;
    return request;
  }

  std::string RolePath(std::string_view role, std::string_view suffix) const {
    return absl::StrCat(run_dir_, "/", role, ".", suffix);
  }

  // Reserve, then Spawn (formal/foreman.tla): the child is in the journal and
  // the table before it exists, and its pid and start time follow it. What
  // the backend refuses is refused before the Reserve: no child is recorded
  // for a turn that cannot start.
  absl::Status Start(std::string_view role, const TurnRequest &request) {
    ASSIGN_OR_RETURN(TurnCommand command, backend_->Command(request));
    std::string stdin_path = "/dev/null";
    if (!command.stdin_text.empty()) {
      // A file, not a pipe: the child reads the prompt to its end and the
      // owner has nothing to feed while it waits.
      stdin_path = RolePath(role, "prompt");
      ASSIGN_OR_RETURN(
          FileDescriptor prompt,
          syscalls::open(stdin_path, O_WRONLY | O_CREAT | O_EXCL, kLogMode));
      RETURN_IF_ERROR(WriteAll(prompt, command.stdin_text));
    }
    RETURN_IF_ERROR(
        journal_.Record({.action = "reserve", .role = std::string(role)}));
    Child &entry = *table_.add_children();
    entry.set_role(std::string(role));
    entry.set_state("reserved");
    int index = table_.children_size() - 1;
    RETURN_IF_ERROR(SaveTable());

    ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
    if (pid == 0) {
      // The child: its own session and process group, so that a stop reaches
      // what it starts (the owner signals the group), then the program.
      if (syscalls::setsid().ok() &&
          RedirectStdio(stdin_path, RolePath(role, "out"),
                        RolePath(role, "err"))
              .ok() &&
          (command.directory.empty() ||
           syscalls::chdir(command.directory).ok())) {
        ReplaceEnvironment(command.environment);
        syscalls::execv(command.program, command.argv).IgnoreError();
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

  // The turn of `role` has ended and been reaped: its result is read from
  // what it printed and kept in <role>.result.json. A turn that failed, or
  // ended without JOB-COMPLETE, is a journal event: the run goes on to its
  // next role (design note section 3: a turn ending is a journal event,
  // never an exit).
  absl::StatusOr<TurnResult> FinishTurn(std::string_view role) {
    ASSIGN_OR_RETURN(FileDescriptor out,
                     syscalls::open(RolePath(role, "out"), O_RDONLY));
    ASSIGN_OR_RETURN(std::string events, ReadAll(out));
    ASSIGN_OR_RETURN(TurnResult result,
                     backend_->Read(events, exit_codes_[std::string(role)]));
    std::string json;
    RETURN_IF_ERROR(google::protobuf::json::MessageToJsonString(
        result, &json, {.always_print_fields_with_no_presence = true}));
    ASSIGN_OR_RETURN(FileDescriptor file,
                     syscalls::open(RolePath(role, "result.json"),
                                    O_WRONLY | O_CREAT | O_EXCL, kLogMode));
    RETURN_IF_ERROR(WriteAll(file, json));
    RETURN_IF_ERROR(backing::Fsync(file));
    std::string_view event = TurnEvent(result);
    if (!event.empty()) {
      RETURN_IF_ERROR(journal_.Record(
          {.action = std::string(event), .role = std::string(role)}));
    }
    return result;
  }

  // ChildExit: the child has exited (its pidfd said so); reaping it records
  // the exit. The child leaves live_ even when the reap fails: a pidfd stays
  // readable, so a child kept for another poll would be found exited for
  // ever. The failure is returned after the exit is recorded.
  absl::Status Reap(size_t index) {
    LiveChild &child = live_[index];
    absl::StatusOr<syscalls::WaitIdResult> exited = wait_(child.pid, WEXITED);
    absl::Status status = exited.status();
    if (exited.ok()) {
      // waitid(2): si_status is the exit status for CLD_EXITED and the signal
      // otherwise; a shell reports a child a signal ended as 128 plus it.
      exit_codes_[child.role] = exited->code == CLD_EXITED
                                    ? exited->status
                                    : kSignalExitBase + exited->status;
    }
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
  std::vector<std::string> environment_;
  FileDescriptor inotify_;
  ChildTable table_;
  std::vector<LiveChild> live_;
  bool stopped_ = false;
  std::unique_ptr<Backend> backend_;
  // How each role's child ended, by role.
  std::map<std::string, int> exit_codes_;
  // Runs the commands around the turns (git, the history checks, the ledger).
  test_first::ProcessRunner runner_;
  Wrapup wrapup_;
  // The run has recorded its end, so a failure after it is not a stop.
  bool ended_ = false;
};

}  // namespace

absl::Status RunOwner(const LaunchSpec &launch, std::string_view run_dir,
                      Journal journal, WaitFn wait,
                      std::vector<std::string> environment) {
  Owner owner(launch, std::string(run_dir), std::move(journal), wait,
              std::move(environment));
  return owner.Run();
}

int RunOwnerProcess(const LaunchSpec &launch, std::string_view run_dir,
                    Claim claim) {
  // The claim is the open file description this process inherited: held until
  // the process ends, however it ends.
  Claim held = std::move(claim);
  if (!syscalls::setsid().ok() ||
      !RedirectStdio("/dev/null", absl::StrCat(run_dir, "/", kOwnerLog),
                     absl::StrCat(run_dir, "/", kOwnerLog))
           .ok()) {
    return 1;
  }
  absl::StatusOr<Journal> journal = Journal::OpenFile(
      absl::StrCat(run_dir, "/", kJournalFile), Journal::Open::kExisting);
  if (!journal.ok()) {
    absl::FPrintF(stderr, "foreman: the journal: %s\n",
                  journal.status().ToString());
    return 1;
  }
  absl::StatusOr<std::vector<std::string>> environment = CurrentEnvironment();
  if (!environment.ok()) {
    absl::FPrintF(stderr, "foreman: the environment: %s\n",
                  environment.status().ToString());
    return 1;
  }
  absl::Status status = RunOwner(launch, run_dir, *std::move(journal),
                                 syscalls::waitid, *std::move(environment));
  if (!status.ok()) {
    absl::FPrintF(stderr, "foreman: the run failed: %s\n", status.ToString());
    return 1;
  }
  return 0;
}

}  // namespace dcfs::foreman
