// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/syscalls_process.h"

#include <linux/sched.h>  // struct clone_args
#include <sched.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "absl/container/fixed_array.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/fd.h"
#include "dcfs/fd_raw.h"
#include "dcfs/status.h"

namespace dcfs::syscalls {

absl::StatusOr<pid_t> fork() {
  pid_t pid = ::fork();
  if (pid == -1) return ErrnoToStatus(errno, "fork");
  return pid;
}

absl::StatusOr<pid_t> clone3(std::span<const pid_t> set_tid) {
  struct clone_args args{};
  args.exit_signal = SIGCHLD;
  args.set_tid = reinterpret_cast<uintptr_t>(set_tid.data());
  args.set_tid_size = set_tid.size();
  auto pid = static_cast<pid_t>(::syscall(SYS_clone3, &args, sizeof(args)));
  if (pid == -1) return ErrnoToStatus(errno, "clone3");
  return pid;
}

absl::Status execv(std::string_view path, std::span<const std::string> argv) {
  const std::string path_str(path);
  // execv(2) takes a mutable array and does not change what it points to.
  absl::FixedArray<char *> args(argv.size() + 1);
  for (size_t i = 0; i < argv.size(); ++i) {
    args[i] = const_cast<char *>(argv[i].c_str());
  }
  args[argv.size()] = nullptr;
  ::execv(path_str.c_str(), args.data());
  return ErrnoToStatus(errno, absl::StrCat("execv(", path, ")"));
}

absl::StatusOr<pid_t> waitpid(pid_t pid, int *status, int options) {
  pid_t rc = ::waitpid(pid, status, options);
  if (rc == -1) return ErrnoToStatus(errno, absl::StrCat("waitpid(", pid, ")"));
  return rc;
}

absl::StatusOr<WaitIdResult> waitid(pid_t pid, int options) {
  // Zeroed, so that si_pid stays 0 when WNOHANG finds nothing (waitid(2)).
  // siginfo_t, P_PID and si_pid come from <signal.h> and <sys/wait.h>, both
  // included; include-cleaner's symbol map has no entry for them.
  // NOLINTBEGIN(misc-include-cleaner)
  siginfo_t info{};
  if (::waitid(P_PID, static_cast<id_t>(pid), &info, options) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("waitid(", pid, ")"));
  }
  return WaitIdResult{
      .pid = info.si_pid, .code = info.si_code, .status = info.si_status};
  // NOLINTEND(misc-include-cleaner)
}

absl::Status kill(pid_t pid, int sig) {
  if (::kill(pid, sig) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("kill(", pid, ", ", sig, ")"));
  }
  return absl::OkStatus();
}

absl::StatusOr<FileDescriptor> socket(int domain, int type, int protocol) {
  int fd = ::socket(domain, type | SOCK_CLOEXEC, protocol);
  if (fd == -1) return ErrnoToStatus(errno, "socket");
  return FdAccess::Wrap(fd);
}

absl::Status bind(const FileDescriptor &fd, const sockaddr &address,
                  socklen_t length) {
  if (::bind(FdAccess::Get(fd), &address, length) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("bind(", FdAccess::Get(fd), ")"));
  }
  return absl::OkStatus();
}

absl::Status connect(const FileDescriptor &fd, const sockaddr &address,
                     socklen_t length) {
  if (::connect(FdAccess::Get(fd), &address, length) == -1) {
    return ErrnoToStatus(errno,
                         absl::StrCat("connect(", FdAccess::Get(fd), ")"));
  }
  return absl::OkStatus();
}

absl::Status dup2(const FileDescriptor &oldfd, int newfd) {
  if (::dup2(FdAccess::Get(oldfd), newfd) == -1) {
    return ErrnoToStatus(
        errno, absl::StrCat("dup2(", FdAccess::Get(oldfd), ", ", newfd, ")"));
  }
  return absl::OkStatus();
}

absl::Status pause() {
  ::pause();
  return ErrnoToStatus(errno, "pause");
}

absl::Status sched_setaffinity(pid_t pid, const cpu_set_t &mask) {
  if (::sched_setaffinity(pid, sizeof(mask), &mask) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("sched_setaffinity(", pid, ")"));
  }
  return absl::OkStatus();
}

void _exit(int status) { ::_exit(status); }

}  // namespace dcfs::syscalls
