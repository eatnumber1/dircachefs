// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/subprocess.h"

#include <linux/prctl.h>
#include <sys/poll.h>
#include <sys/signalfd.h>
#include <sys/types.h>

// setenv(3) and clearenv(3): misc-include-cleaner attributes them to this C
// header.
// NOLINTNEXTLINE(modernize-deprecated-headers): it is defined here.
#include <stdlib.h>
#include <sys/socket.h>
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
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"

namespace dcfs {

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

// In the child: adds `setting`'s environment to the one that execv(2) hands on
// (execve(2) is banned, tools/banned_symbols.txt), or makes it that. An error
// when a variable could not be set (setenv(3): ENOMEM, or EINVAL for a name
// that is empty or has '='): the program must not run with part of its
// environment.
absl::Status SetEnvironment(const ProgramSetting &setting) {
  // NOLINTBEGIN(concurrency-mt-unsafe): the child has one thread, and a caller
  // that passes an environment had one when it forked (subprocess.h).
  if (setting.replace_environment) clearenv();
  // Stops at the first variable that fails, in order.
  for (const auto &[name, value] : setting.environment) {
    if (setenv(name.c_str(), value.c_str(), 1) != 0) {
      return ErrnoToStatus(errno, "setenv " + name);
    }
  }
  return absl::OkStatus();
  // NOLINTEND(concurrency-mt-unsafe)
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
    changed.Update(syscalls::setresgid(gid, gid, gid));
    changed.Update(syscalls::setresuid(uid, uid, uid));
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

// In the child, its output redirected: enters `setting`'s directory, adds its
// environment and executes the program; exits 127 when one of them fails.
[[noreturn]] void Exec(std::string_view path, std::span<const std::string> argv,
                       const ProgramSetting &setting, pid_t caller) {
  // The status subprocess.h gives a program that cannot be executed.
  constexpr int kNotExecuted = 127;
  if (!setting.directory.empty() && !syscalls::chdir(setting.directory).ok()) {
    syscalls::_exit(kNotExecuted);
  }
  if (!SetEnvironment(setting).ok()) syscalls::_exit(kNotExecuted);
  if (setting.forwarded_signals != nullptr) {
    sigset_t none;
    sigemptyset(&none);
    // pthread_sigmask(3) fails only with EINVAL, for an invalid `how`.
    syscalls::pthread_sigmask(SIG_SETMASK, none).IgnoreError();
  }
  if (!SetIdentity(setting, caller).ok()) syscalls::_exit(kNotExecuted);
  syscalls::execv(path, argv).IgnoreError();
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
};

// Sends the child the signal that is pending in `forwarding`. A child that
// has exited but is not yet waited for takes it and ignores it.
void Forward(const Forwarding &forwarding) {
  signalfd_siginfo info = {};
  absl::StatusOr<size_t> got =
      BackingRead(forwarding.signals, &info, sizeof(info));
  if (!got.ok() || *got != sizeof(info)) return;
  syscalls::pidfd_send_signal(forwarding.child,
                              static_cast<int>(info.ssi_signo))
      .IgnoreError();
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
  // Where to send the signals of ProgramSetting::forwarded_signals, if any.
  std::optional<Forwarding> forwarding;
};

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
    // passes; and with no wait to interrupt, a signal has no EINTR to cause.
    // SendSome also runs when poll wakes with POLLHUP or POLLERR and no
    // POLLOUT, the child gone while the buffer is full: unix_release_sock
    // (net/unix/af_unix.c) has then set SEND_SHUTDOWN on this end, and
    // unix_stream_sendmsg answers that with EPIPE before it looks at room.
    // Both are pinned in the kernel facts test (UnixSocketFactsTest).
    int error = StatusToErrno(sent.status());
    if (error != EPIPE && error != ECONNRESET) return sent.status();
    rest = {};
  }
  if (rest.empty()) {
    streams.input.reset();
    streams.input_socket.first.Close().IgnoreError();
  }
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
  streams.output.resize(old_size + got.value_or(0));
  RETURN_IF_ERROR(got.status());
  if (*got == 0) streams.reading = false;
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
// pending.
void ForwardIfReady(const std::optional<Forwarding> &forwarding,
                    const syscalls::PollEntry &entry) {
  if (forwarding.has_value() && entry.revents != 0) Forward(*forwarding);
}

// Sends the input and reads the output together, until both are done: one
// that waited for the other would block when the child, as `cat` does, writes
// before it has read it all. It waits for the sockets, with no time limit.
absl::Status Exchange(Streams &streams) {
  if (streams.input.has_value() && streams.input->empty()) {
    streams.input.reset();
    streams.input_socket.first.Close().IgnoreError();
  }
  while (streams.input.has_value() || streams.reading) {
    // The entries' places in `entries`.
    constexpr size_t kInput = 0;
    constexpr size_t kOutput = 1;
    constexpr size_t kSignals = 2;
    std::array<syscalls::PollEntry, kSignals + 1> entries{
        {{.fd = Watched(streams.input.has_value(), streams.input_socket.first),
          .events = POLLOUT},
         {.fd = Watched(streams.reading, streams.output_socket.first),
          .events = POLLIN},
         {.fd = Signals(streams.forwarding), .events = POLLIN}}};
    absl::StatusOr<int> ready =
        syscalls::poll(entries, absl::InfiniteDuration());
    if (!ready.ok() && StatusToErrno(ready.status()) == EINTR) continue;
    RETURN_IF_ERROR(ready.status());
    ForwardIfReady(streams.forwarding, entries[kSignals]);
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
// signal that arrives with the exit stays pending for the next child. Fails
// when poll does; the caller then waits for the child without forwarding.
absl::Status ForwardUntilExit(const Forwarding &forwarding) {
  while (true) {
    std::array<syscalls::PollEntry, 2> entries{
        {{.fd = forwarding.child, .events = POLLIN},
         {.fd = forwarding.signals, .events = POLLIN}}};
    absl::StatusOr<int> ready =
        syscalls::poll(entries, absl::InfiniteDuration());
    if (!ready.ok() && StatusToErrno(ready.status()) == EINTR) continue;
    RETURN_IF_ERROR(ready.status());
    if (entries[0].revents != 0) return absl::OkStatus();
    Forward(forwarding);
  }
}

// Sets up the forwarding of `setting`'s signals to `child`, if it has any. When
// that fails the child is killed, not left to run unsignalled; the caller
// still waits for it.
absl::Status StartForwarding(int child, const ProgramSetting &setting,
                             std::optional<Forwarding> &forwarding) {
  if (setting.forwarded_signals == nullptr) return absl::OkStatus();
  absl::StatusOr<FileDescriptor> pidfd = syscalls::pidfd_open(child);
  if (!pidfd.ok()) {
    syscalls::kill(child, SIGKILL).IgnoreError();
    return pidfd.status();
  }
  forwarding.emplace(Forwarding{.signals = *setting.forwarded_signals,
                                .child = *std::move(pidfd)});
  return absl::OkStatus();
}

}  // namespace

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
  pid_t caller = syscalls::getpid();
  ASSIGN_OR_RETURN(auto child, syscalls::fork());
  if (child == 0) {
    // dup2 can fail even for open descriptors (EBUSY, racing an open of the
    // new one, on Linux): the program does not run, as the doc says.
    if (!Redirect(capture, pipe.second).ok() ||
        !RedirectInput(setting, standard_input.second).ok()) {
      syscalls::_exit(kNotRedirected);
    }
    Exec(path, argv, setting, caller);
  }
  ProgramRun run;
  standard_input.second.Close().IgnoreError();
  pipe.second.Close().IgnoreError();
  std::optional<Forwarding> forwarding;
  absl::Status watched = StartForwarding(child, setting, forwarding);
  Streams streams{.input_socket = standard_input,
                  .output_socket = pipe,
                  .input = setting.input,
                  .reading = capture != Capture::kNothing,
                  .output = run.output,
                  .forwarding = std::move(forwarding)};
  absl::Status exchanged = watched.ok() ? Exchange(streams) : watched;
  absl::Status read = absl::OkStatus();
  if (!exchanged.ok()) {
    read = exchanged;
    // A child with output pending is blocked writing it, and one with input
    // pending reading it; it ends only when nobody can use either any more
    // (EPIPE).
    pipe.first.Close().IgnoreError();
    standard_input.first.Close().IgnoreError();
    run.output.clear();
  }
  // Fails only when poll does; the child is then waited for unforwarded.
  if (streams.forwarding.has_value()) {
    ForwardUntilExit(*streams.forwarding).IgnoreError();
  }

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

}  // namespace dcfs
