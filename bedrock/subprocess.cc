// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/subprocess.h"

#include <linux/prctl.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

// include-cleaner attributes sigset_t to this header, and sigemptyset(3) and
// SIG_SETMASK to <signal.h>, not <csignal>.
#include <bits/types/sigset_t.h>
// NOLINTNEXTLINE(modernize-deprecated-headers): the declarations' header.
#include <signal.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"

namespace bedrock {

absl::StatusOr<std::string> ReadAll(const FileDescriptor &fd) {
  std::string text;
  char buffer[4096];
  while (true) {
    ASSIGN_OR_RETURN(size_t n, syscalls::read(fd, buffer, sizeof(buffer)));
    if (n == 0) return text;
    text.append(buffer, n);
  }
}

namespace {

// In the child: `capture`'s streams become `fd`.
absl::Status Redirect(Capture capture, const FileDescriptor &fd) {
  if (capture == Capture::kNothing) return absl::OkStatus();
  RETURN_IF_ERROR(syscalls::dup2(fd, STDOUT_FILENO));
  if (capture == Capture::kOutput) {
    RETURN_IF_ERROR(syscalls::dup2(fd, STDERR_FILENO));
  }
  return absl::OkStatus();
}

// The status subprocess.h gives a program whose output or input could not be
// redirected.
constexpr int kNotRedirected = 126;

// The environment this process was given or has made, each `NAME=value`.
// environ is a null-ended array with no count: ranges::find walks it to the
// null (the entries are the library's), and the span is over what it found.
std::vector<std::string_view> InheritedEnvironment() {
  std::vector<std::string_view> entries;
  // Null after clearenv(3): an empty environment.
  auto *const first = environ;
  if (first == nullptr) return entries;
  auto count = std::distance(
      first, std::ranges::find(first, std::unreachable_sentinel, nullptr));
  for (std::string_view entry : SpanOf(first, static_cast<size_t>(count))) {
    entries.emplace_back(entry);
  }
  return entries;
}

// The child's whole environment, each entry `NAME=value`, made before the
// fork: the caller's own with `setting`'s variables laid over it (a variable
// the caller has is replaced where it stands, a repeated one is the last
// given, a new one comes last), or, with replace_environment, those alone.
// An error for a name that is empty or has '=' or a NUL (setenv(3) refuses the
// first two): the program must not run with part of its environment.
absl::StatusOr<std::vector<std::string>> ChildEnvironment(
    const ProgramSetting &setting) {
  std::vector<std::string> entries;
  if (!setting.replace_environment) {
    for (std::string_view entry : InheritedEnvironment()) {
      entries.emplace_back(entry);
    }
  }
  for (const auto &[name, value] : setting.environment) {
    if (name.empty() ||
        name.find_first_of(std::string_view("=\0", 2)) != std::string::npos) {
      return InvalidArgumentErrorBuilder() << "an environment variable's name "
                                              "is empty or has '=' or a NUL: \""
                                           << absl::CEscape(name) << "\"";
    }
    std::string prefix = absl::StrCat(name, "=");
    std::string entry = absl::StrCat(prefix, value);
    auto found = absl::c_find_if(entries, [&prefix](const std::string &have) {
      return absl::StartsWith(have, prefix);
    });
    if (found == entries.end()) {
      entries.push_back(std::move(entry));
    } else {
      *found = std::move(entry);
    }
  }
  return entries;
}

// In the child: becomes the user of `setting`, if it has one, and asks to be
// killed with the caller, if it does; in that order (the change of
// credentials clears the request).
absl::Status SetIdentity(const ProgramSetting &setting, pid_t caller) {
  absl::Status changed = absl::OkStatus();
  // Each step is made whatever the one before did: a refused change is the
  // same refusal for all of them, and the child does not run (the first
  // error is the one given).
  if (setting.credentials.has_value()) {
    auto [uid, gid] = *setting.credentials;
    changed.Update(syscalls::setgroups({}));
    changed.Update(syscalls::setresgid_of_this_thread(gid, gid, gid));
    changed.Update(syscalls::setresuid_of_this_thread(uid, uid, uid));
  }
  if (setting.die_with_caller) {
    changed.Update(syscalls::prctl<PR_SET_PDEATHSIG>(SIGKILL));
    // A caller that ended before the request was made sent no signal.
    if (syscalls::getppid() != caller) {
      changed.Update(absl::FailedPreconditionError("the caller has ended"));
    }
  }
  return changed;
}

// In the child, its output redirected: enters the directory, and executes the
// program with its environment, which `plan` made before the fork; exits 127
// when one of them fails.
[[noreturn]] void Exec(const syscalls::ExecPlan &plan,
                       const ProgramSetting &setting, pid_t caller) {
  // The status subprocess.h gives a program that cannot be executed.
  constexpr int kNotExecuted = 127;
  if (plan.Enter() != 0) syscalls::_exit(kNotExecuted);
  if (setting.forwarded_signals != nullptr) {
    sigset_t none;
    sigemptyset(&none);
    // The child starts with no signal blocked: one that cannot be unblocked
    // does not run the program, as when its credentials are refused.
    if (!syscalls::pthread_sigmask(SIG_SETMASK, none).ok()) {
      syscalls::_exit(kNotExecuted);
    }
  }
  if (!SetIdentity(setting, caller).ok()) syscalls::_exit(kNotExecuted);
  plan.Exec();
  syscalls::_exit(kNotExecuted);
}

// In the child: its standard input becomes `fd`, if it has input.
absl::Status RedirectInput(const ProgramSetting &setting,
                           const FileDescriptor &fd) {
  if (!setting.input.has_value()) return absl::OkStatus();
  return syscalls::dup2(fd, STDIN_FILENO);
}

// The signals to send, and the child to send them to (a pidfd: a signal never
// reaches another process that has taken the child's pid).
struct Forwarding {
  const FileDescriptor &signals;
  FileDescriptor child;
  // Whose pidfd `child` is, for what is logged.
  pid_t pid;
};

// Sends the child the signal that is pending in `forwarding`. A child that
// has exited but is not yet waited for takes it and ignores it, and one that
// was reaped already (SIGCHLD ignored) has gone: ESRCH, nobody to signal
// (kernel/signal.c:kill_pid_info_type, Linux v6.12.122, v6.18.68 and v7.3.9,
// finds no task for a pid that was released). Any other failure of the send is
// logged and the run goes on: the child's own status is what the caller needs.
// A failed read of the signalfd is returned: it stays ready, so reading it
// again would not end. Every caller's signalfd comes from syscalls::signalfd,
// which blocks, so a read after a ready poll does not meet EAGAIN.
// Pinned: PidfdSignalTest.AZombieTakesTheSignalAndAReapedChildIsEsrch
absl::Status Forward(const Forwarding &forwarding) {
  ASSIGN_OR_RETURN(int signal, syscalls::signalfd_read(forwarding.signals));
  absl::Status sent = syscalls::pidfd_send_signal(forwarding.child, signal);
  if (!sent.ok() && StatusToErrno(sent) != ESRCH) {
    LOG(ERROR) << "Could not forward signal " << signal << " to process "
               << forwarding.pid << ": " << sent;
  }
  return absl::OkStatus();
}

// Said once when the forwarding ends before the child does: the child is then
// waited for without it, and its own status is what the caller gets.
void StopForwarding(const Forwarding &forwarding, const absl::Status &why) {
  LOG(ERROR) << "Signals are no longer forwarded to process " << forwarding.pid
             << ", which is waited for without them: " << why;
}

// The parent's two streams with the child: what is left of its input to send
// (absent: none was asked for) and the output to read, each on the socket
// whose other end the child has.
struct Streams {
  std::pair<FileDescriptor, FileDescriptor> &input_socket;
  std::pair<FileDescriptor, FileDescriptor> &output_socket;
  std::optional<std::string_view> input;
  bool reading;
  std::string &output;
  // ProgramSetting::on_output.
  std::optional<absl::FunctionRef<void(std::string_view)>> on_output;
  // The child whose end is the output's (ProgramSetting::
  // output_ends_with_child), or not valid.
  FileDescriptor ends_with;
  // Where to send the signals of ProgramSetting::forwarded_signals, if any.
  std::optional<Forwarding> forwarding;
};

// Ends the input: the child reads the end of it.
void EndInput(Streams &streams) {
  streams.input.reset();
  LogIfFailed(streams.input_socket.first.Close(),
              "the close of the child's input");
}

// Sends what the socket takes of the input now, and ends the input (the child
// reads the end of it) when it is all sent or the child has gone (EPIPE or
// ECONNRESET, with no SIGPIPE): its wait status says why, not this call.
absl::Status SendSome(Streams &streams, std::string_view &rest) {
  // chosen: 64 KiB per send; the output of a run does not depend on it.
  constexpr size_t kSendBytes = 65536;
  absl::StatusOr<size_t> sent = syscalls::send(
      streams.input_socket.first, rest.data(),
      std::min(rest.size(), kSendBytes), MSG_NOSIGNAL | MSG_DONTWAIT);
  if (sent.ok()) {
    rest.remove_prefix(*sent);
  } else {
    // The send follows a POLLOUT, with MSG_DONTWAIT: on a unix socket it then
    // gets neither EAGAIN nor EINTR. POLLOUT is unix_writable (net/unix/
    // af_unix.c), the socket's allocated memory times four within its send
    // buffer, so the check of sock_alloc_send_pskb (net/core/sock.c) for room
    // passes; and MSG_DONTWAIT never waits, so a signal has no wait to cut
    // short. SendSome also runs with no POLLOUT, the child gone while the
    // buffer is full: unix_release_sock has then set SEND_SHUTDOWN, which
    // unix_stream_sendmsg answers with EPIPE before it looks at room.
    // Pinned: UnixSocketFactsTest.ASendAfterPolloutOfMoreThanTheRoomSendsPartOfIt
    // Pinned: UnixSocketFactsTest.ASendToAClosedPeerOfAFullSocketIsEpipeNotEagain
    int error = StatusToErrno(sent.status());
    if (error != EPIPE && error != ECONNRESET) return sent.status();
    rest = {};
  }
  if (rest.empty()) EndInput(streams);
  return absl::OkStatus();
}

// Reads what the child's output has now; its end ends the reading.
absl::Status ReadSome(Streams &streams) {
  // chosen: 4 KiB, one page on x86-64; the output does not depend on it.
  constexpr size_t kReadBytes = 4096;
  size_t old_size = streams.output.size();
  streams.output.resize(old_size + kReadBytes);
  std::span<char> room = std::span(streams.output).subspan(old_size);
  absl::StatusOr<size_t> got =
      syscalls::read(streams.output_socket.first, room.data(), room.size());
  if (!got.ok()) {
    streams.output.resize(old_size);
    return got.status();
  }
  streams.output.resize(old_size + *got);
  if (*got == 0) {
    streams.reading = false;
  } else if (streams.on_output.has_value()) {
    (*streams.on_output)(std::string_view(streams.output).substr(old_size));
  }
  return absl::OkStatus();
}

// The child has ended, and its streams with it: reads the output that is there
// now, which has all of the child's. After the shutdown another process that
// has the output can add nothing (EPIPE), so the reads come to an end.
absl::Status EndWithChild(Streams &streams) {
  if (streams.input.has_value()) EndInput(streams);
  if (!streams.reading) return absl::OkStatus();
  RETURN_IF_ERROR(syscalls::shutdown(streams.output_socket.first, SHUT_RD));
  while (streams.reading) RETURN_IF_ERROR(ReadSome(streams));
  return absl::OkStatus();
}

// `fd` if it is to be polled, else none (poll ignores it).
absl::optional_ref<const FileDescriptor> Watched(bool active,
                                                 const FileDescriptor &fd) {
  if (active) return fd;
  return {};
}

// The signals to be polled, if there are any to forward.
absl::optional_ref<const FileDescriptor> Signals(
    const std::optional<Forwarding> &forwarding) {
  if (!forwarding.has_value()) return {};
  return forwarding->signals;
}

// Sends the child the signal that `entry`, the poll of the signals, found
// pending. A signal that cannot be read ends the forwarding, said once: the
// child is then waited for without it.
void ForwardIfReady(Streams &streams, const syscalls::PollEntry &entry) {
  if (!streams.forwarding.has_value() || entry.revents == 0) return;
  if (absl::Status forwarded = Forward(*streams.forwarding); !forwarded.ok()) {
    StopForwarding(*streams.forwarding, forwarded);
    streams.forwarding.reset();
  }
}

// Sends the input and reads the output together, until both are done: one
// that waited for the other would block when the child, as `cat` does, writes
// before it has read it all. It waits for the sockets, with no time limit.
absl::Status Exchange(Streams &streams) {
  if (streams.input.has_value() && streams.input->empty()) {
    EndInput(streams);
  }
  while (streams.input.has_value() || streams.reading) {
    // The entries' places in `entries`.
    constexpr size_t kInput = 0;
    constexpr size_t kOutput = 1;
    constexpr size_t kSignals = 2;
    constexpr size_t kEnd = 3;
    std::array<syscalls::PollEntry, kEnd + 1> entries{
        {{.fd = Watched(streams.input.has_value(), streams.input_socket.first),
          .events = POLLOUT},
         {.fd = Watched(streams.reading, streams.output_socket.first),
          .events = POLLIN},
         {.fd = Signals(streams.forwarding), .events = POLLIN},
         {.fd = Watched(streams.ends_with.valid(), streams.ends_with),
          .events = POLLIN}}};
    absl::StatusOr<int> ready =
        syscalls::poll(entries, absl::InfiniteDuration());
    if (!ready.ok() && StatusToErrno(ready.status()) == EINTR) continue;
    RETURN_IF_ERROR(ready.status());
    ForwardIfReady(streams, entries[kSignals]);
    if (entries[kEnd].revents != 0) return EndWithChild(streams);
    if (streams.input.has_value() && entries[kInput].revents != 0) {
      RETURN_IF_ERROR(SendSome(streams, *streams.input));
    }
    if (streams.reading && entries[kOutput].revents != 0) {
      RETURN_IF_ERROR(ReadSome(streams));
    }
  }
  return absl::OkStatus();
}

// Waits until the child has exited, sending it the signals that arrive, which
// is all the waiting there is to a child that is waited for with waitpid. A
// signal that arrives with the exit stays pending for the next child. When
// poll or the read of a signal fails the caller waits for the child without
// forwarding: said in the log, and the child's own status is what the caller
// gets.
void ForwardUntilExit(const Forwarding &forwarding) {
  while (true) {
    std::array<syscalls::PollEntry, 2> entries{
        {{.fd = forwarding.child, .events = POLLIN},
         {.fd = forwarding.signals, .events = POLLIN}}};
    absl::StatusOr<int> ready =
        syscalls::poll(entries, absl::InfiniteDuration());
    if (!ready.ok() && StatusToErrno(ready.status()) == EINTR) continue;
    if (!ready.ok()) {
      StopForwarding(forwarding, ready.status());
      return;
    }
    if (entries[0].revents != 0) return;
    if (absl::Status forwarded = Forward(forwarding); !forwarded.ok()) {
      StopForwarding(forwarding, forwarded);
      return;
    }
  }
}

// A pidfd of `child`. When there is none the child is killed, not left to run
// unwatched and unsignalled; the caller still waits for it.
absl::StatusOr<FileDescriptor> OpenChild(int child) {
  absl::StatusOr<FileDescriptor> pidfd = syscalls::pidfd_open(child);
  if (pidfd.ok()) return pidfd;
  absl::Status killed = syscalls::kill(child, SIGKILL);
  if (killed.ok()) return pidfd.status();
  // Nothing bounds the wait that follows: the child runs on, unsignalled,
  // and RunProgram returns when it ends by itself.
  return absl::StatusBuilder(pidfd.status())
         << " (and the child was not killed, so it runs on unsignalled and"
            " is waited for until it ends: "
         << killed << ")";
}

// Opens what `setting` asks RunProgram to know of `child`: where to forward
// its signals, and whose end is the output's.
absl::Status Watch(int child, const ProgramSetting &setting,
                   std::optional<Forwarding> &forwarding,
                   FileDescriptor &ends_with) {
  if (setting.output_ends_with_child) {
    ASSIGN_OR_RETURN(ends_with, OpenChild(child));
  }
  if (setting.forwarded_signals == nullptr) return absl::OkStatus();
  ASSIGN_OR_RETURN(FileDescriptor pidfd, OpenChild(child));
  forwarding.emplace(Forwarding{.signals = *setting.forwarded_signals,
                                .child = std::move(pidfd),
                                .pid = child});
  return absl::OkStatus();
}

}  // namespace

std::vector<std::string> CallersEnvironment() {
  std::vector<std::string> entries;
  for (std::string_view entry : InheritedEnvironment()) {
    entries.emplace_back(entry);
  }
  return entries;
}

absl::StatusOr<ProgramRun> RunProgram(std::string_view path,
                                      std::span<const std::string> argv,
                                      Capture capture,
                                      const ProgramSetting &setting) {
  std::pair<FileDescriptor, FileDescriptor> pipe;
  if (capture != Capture::kNothing) {
    ASSIGN_OR_RETURN(pipe, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  }
  std::pair<FileDescriptor, FileDescriptor> standard_input;
  if (setting.input.has_value()) {
    ASSIGN_OR_RETURN(standard_input,
                     syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  }
  // Everything the child needs that allocates is made here, before the fork.
  ASSIGN_OR_RETURN(std::vector<std::string> environment,
                   ChildEnvironment(setting));
  syscalls::ExecPlan plan(path, argv, environment, setting.directory);
  pid_t caller = syscalls::getpid();
  ASSIGN_OR_RETURN(auto child, syscalls::fork());
  if (child == 0) {
    // dup2 can fail even for open descriptors (EBUSY, racing an open of the
    // new one, on Linux): the program does not run, as the doc says.
    if (!Redirect(capture, pipe.second).ok() ||
        !RedirectInput(setting, standard_input.second).ok()) {
      syscalls::_exit(kNotRedirected);
    }
    Exec(plan, setting, caller);
  }
  ProgramRun run;
  LogIfFailed(standard_input.second.Close(), "the close of the child's end");
  LogIfFailed(pipe.second.Close(), "the close of the child's end");
  std::optional<Forwarding> forwarding;
  FileDescriptor ends_with;
  absl::Status watched = Watch(child, setting, forwarding, ends_with);
  Streams streams{.input_socket = standard_input,
                  .output_socket = pipe,
                  .input = setting.input,
                  .reading = capture != Capture::kNothing,
                  .output = run.output,
                  .on_output = setting.on_output,
                  .ends_with = std::move(ends_with),
                  .forwarding = std::move(forwarding)};
  absl::Status exchanged = watched.ok() ? Exchange(streams) : watched;
  absl::Status read = absl::OkStatus();
  if (!exchanged.ok()) {
    read = exchanged;
    // A child with output pending is blocked writing it, and one with input
    // pending reading it; it ends only when nobody can use either any more
    // (EPIPE).
    LogIfFailed(pipe.first.Close(), "the close of the child's output");
    LogIfFailed(standard_input.first.Close(), "the close of the child's input");
    run.output.clear();
  }
  if (streams.forwarding.has_value()) ForwardUntilExit(*streams.forwarding);

  while (true) {
    auto reaped = syscalls::waitpid(child, &run.wait_status, 0);
    if (reaped.ok()) break;
    if (StatusToErrno(reaped.status()) != EINTR) {
      return absl::StatusBuilder(reaped.status())
             << "while waiting for " << path;
    }
  }
  RETURN_IF_ERROR(read);
  return run;
}

}  // namespace bedrock
