// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/subprocess.h"

// setenv(3) and clearenv(3): misc-include-cleaner attributes them to this C
// header.
// NOLINTNEXTLINE(modernize-deprecated-headers): it is defined here.
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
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

// In the child, its output redirected: enters `setting`'s directory, adds its
// environment and executes the program; exits 127 when one of them fails.
[[noreturn]] void Exec(std::string_view path, std::span<const std::string> argv,
                       const ProgramSetting &setting) {
  // The status subprocess.h gives a program that cannot be executed.
  constexpr int kNotExecuted = 127;
  if (!setting.directory.empty() && !syscalls::chdir(setting.directory).ok()) {
    syscalls::_exit(kNotExecuted);
  }
  if (!SetEnvironment(setting).ok()) syscalls::_exit(kNotExecuted);
  syscalls::execv(path, argv).IgnoreError();
  syscalls::_exit(kNotExecuted);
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
  ASSIGN_OR_RETURN(pid_t child, syscalls::fork());
  if (child == 0) {
    // dup2 can fail even for open descriptors (EBUSY, racing an open of the
    // new one, on Linux): the program does not run, as the doc says.
    if (!Redirect(capture, pipe.second).ok()) syscalls::_exit(126);
    Exec(path, argv, setting);
  }
  ProgramRun run;
  absl::Status read = absl::OkStatus();
  if (capture != Capture::kNothing) {
    pipe.second.Close().IgnoreError();
    absl::StatusOr<std::string> output = ReadAll(pipe.first);
    if (output.ok()) {
      run.output = *std::move(output);
    } else {
      read = output.status();
      // A child with output pending is blocked writing it; it ends only when
      // nobody can read it any more (EPIPE).
      pipe.first.Close().IgnoreError();
    }
  }
  while (true) {
    absl::StatusOr<pid_t> reaped =
        syscalls::waitpid(child, &run.wait_status, 0);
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
