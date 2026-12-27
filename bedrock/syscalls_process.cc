// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/syscalls_process.h"

#include <bits/types/struct_sched_param.h>
#include <linux/sched.h>  // struct clone_args
#include <sched.h>
#include <signal.h>
#include <spawn.h>
// include-cleaner looks for _Exit in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the function's header
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/fixed_array.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/fd.h"
#include "bedrock/fd_raw.h"
#include "bedrock/status.h"

namespace bedrock::syscalls {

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

namespace {

// The null-ended array of C strings the exec family and posix_spawn take;
// the strings stay `text`'s: those calls take a mutable array and do not
// change what it points to.
absl::FixedArray<char *> CStringArray(std::span<const std::string> text) {
  absl::FixedArray<char *> pointers(text.size() + 1);
  for (size_t i = 0; i < text.size(); ++i) {
    pointers[i] = const_cast<char *>(text[i].c_str());
  }
  pointers[text.size()] = nullptr;
  return pointers;
}

}  // namespace

absl::Status execv(std::string_view path, std::span<const std::string> argv) {
  const std::string path_str(path);
  absl::FixedArray<char *> args = CStringArray(argv);
  ::execv(path_str.c_str(), args.data());
  return ErrnoToStatus(errno, absl::StrCat("execv(", path, ")"));
}

absl::Status execve(std::string_view path, std::span<const std::string> argv,
                    std::span<const std::string> envp) {
  std::string path_str(path);
  absl::FixedArray<char *> args = CStringArray(argv);
  absl::FixedArray<char *> environment = CStringArray(envp);
  ::execve(path_str.c_str(), args.data(), environment.data());
  return ErrnoToStatus(errno, absl::StrCat("execve(", path, ")"));
}

// What ExecPlan holds: the strings and, over them, the arrays execve takes.
struct ExecPlan::Image {
  Image(std::string_view path_in, std::span<const std::string> argv_in,
        std::span<const std::string> envp_in, std::string_view directory_in)
      : path(path_in),
        directory(directory_in),
        argv(argv_in.begin(), argv_in.end()),
        envp(envp_in.begin(), envp_in.end()) {
    for (std::string &entry : argv) argv_pointers.push_back(entry.data());
    argv_pointers.push_back(nullptr);
    for (std::string &entry : envp) envp_pointers.push_back(entry.data());
    envp_pointers.push_back(nullptr);
  }

  std::string path;
  std::string directory;
  std::vector<std::string> argv;
  std::vector<std::string> envp;
  std::vector<char *> argv_pointers;
  std::vector<char *> envp_pointers;
};

ExecPlan::ExecPlan(std::string_view path, std::span<const std::string> argv,
                   std::span<const std::string> envp,
                   std::string_view directory)
    : image_(std::make_unique<Image>(path, argv, envp, directory)) {}

ExecPlan::~ExecPlan() = default;

int ExecPlan::Enter() const {
  if (image_->directory.empty()) return 0;
  return ::chdir(image_->directory.c_str()) == 0 ? 0 : errno;
}

int ExecPlan::Exec() const {
  ::execve(image_->path.c_str(), image_->argv_pointers.data(),
           image_->envp_pointers.data());
  return errno;
}

absl::StatusOr<pid_t> posix_spawn(std::string_view path,
                                  std::span<const SpawnAction> actions,
                                  std::span<const std::string> argv,
                                  std::span<const std::string> envp) {
  posix_spawn_file_actions_t file_actions;
  // glibc's posix_spawn_file_actions_init only zeroes the object and returns 0,
  // so its result needs no check.
  int error = posix_spawn_file_actions_init(&file_actions);
  for (const SpawnAction &action : actions) {
    switch (action.kind) {
      case SpawnAction::Kind::kChdir:
        error = posix_spawn_file_actions_addchdir_np(&file_actions,
                                                     action.path.c_str());
        break;
      case SpawnAction::Kind::kOpen:
        error = posix_spawn_file_actions_addopen(&file_actions, action.target,
                                                 action.path.c_str(),
                                                 action.flags, action.mode);
        break;
      case SpawnAction::Kind::kDup2:
        error = posix_spawn_file_actions_adddup2(&file_actions, action.source,
                                                 action.target);
        break;
    }
    if (error != 0) break;
  }
  pid_t pid = 0;
  if (error == 0) {
    std::string path_str(path);
    absl::FixedArray<char *> args = CStringArray(argv);
    absl::FixedArray<char *> environment = CStringArray(envp);
    error = ::posix_spawn(&pid, path_str.c_str(), &file_actions, nullptr,
                          args.data(), environment.data());
  }
  posix_spawn_file_actions_destroy(&file_actions);
  if (error != 0) {
    return ErrnoToStatus(error, absl::StrCat("posix_spawn(", path, ")"));
  }
  return pid;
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

absl::Status dup2(const FileDescriptor &oldfd, const FileDescriptor &newfd) {
  return dup2(oldfd, FdAccess::Get(newfd));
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

absl::Status shutdown(const FileDescriptor &fd, int how) {
  if (::shutdown(FdAccess::Get(fd), how) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("shutdown(", how, ")"));
  }
  return absl::OkStatus();
}

absl::StatusOr<cpu_set_t> sched_getaffinity(pid_t pid) {
  cpu_set_t mask = {};
  if (::sched_getaffinity(pid, sizeof(mask), &mask) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("sched_getaffinity(", pid, ")"));
  }
  return mask;
}

absl::Status sched_setscheduler(pid_t pid, int policy, int priority) {
  struct sched_param param = {.sched_priority = priority};
  if (::sched_setscheduler(pid, policy, &param) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("sched_setscheduler(", pid, ")"));
  }
  return absl::OkStatus();
}

void _exit(int status) { ::_exit(status); }

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wreserved-identifier"
void _Exit(int status) { ::_Exit(status); }
#pragma clang diagnostic pop

}  // namespace bedrock::syscalls
