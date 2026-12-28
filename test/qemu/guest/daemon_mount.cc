// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/daemon_mount.h"

#include <fcntl.h>
// include-cleaner looks for SIGKILL in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <signal.h>
// include-cleaner looks for SEEK_SET in <stdio.h>, not <cstdio>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdio.h>
// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

absl::StatusOr<int> Wait(pid_t pid) {
  int wait_status = 0;
  RETURN_IF_ERROR(syscalls::waitpid(pid, &wait_status, 0).status());
  return wait_status;
}

enum class MountWait { kMounted, kDaemonExited };

// Whether a mount of type `type` at `mountpoint` is in the table that `mounts`
// (an open /proc/self/mounts) reads, or the process `pidfd` is of exits first.
// The type is matched too: the mount point may be a mount already. The
// daemon's exit is the event to wait on, not a timer. poll(2) on
// /proc/self/mounts reports POLLPRI|POLLERR when the mount table changed since
// the open or the last report (fs/proc_namespace.c:mounts_poll (Linux
// v7.3-rc7); the open records the table's event count,
// fs/proc_namespace.c:mounts_open_common).
absl::StatusOr<MountWait> WaitForMount(const FileDescriptor &mounts,
                                       const FileDescriptor &pidfd,
                                       std::string_view mountpoint,
                                       std::string_view type) {
  // proc_pid_mounts(5): the spec, the mount point, the type.
  std::string needle = absl::StrCat(" ", mountpoint, " ", type, " ");
  for (;;) {
    RETURN_IF_ERROR(BackingLseek(mounts, 0, SEEK_SET).status());
    ASSIGN_OR_RETURN(std::string table, ReadAllFromBacking(mounts));
    if (absl::StrContains(table, needle)) return MountWait::kMounted;
    syscalls::PollEntry fds[2] = {{.fd = mounts, .events = POLLPRI | POLLERR},
                                  {.fd = pidfd, .events = POLLIN}};
    RETURN_IF_ERROR(syscalls::poll(fds, absl::InfiniteDuration()).status());
    if ((fds[1].revents & POLLIN) != 0) return MountWait::kDaemonExited;
  }
}

}  // namespace

DaemonMount::DaemonMount(DaemonSpec spec, pid_t pid, std::string log_path,
                         FileDescriptor log_reader)
    : spec_(std::move(spec)),
      pid_(pid),
      log_path_(std::move(log_path)),
      log_reader_(std::move(log_reader)) {}

absl::Status DaemonMount::CloseLog() { return log_reader_.Close(); }

// NOLINTNEXTLINE(bugprone-exception-escape): dcfs does not use exceptions
DaemonMount::~DaemonMount() {
  // Every step runs, whatever the one before it did.
  if (pid_.has_value()) {
    if (absl::Status s = syscalls::kill(*pid_, SIGKILL); !s.ok()) {
      LOG(ERROR) << "Cleaning up the mount on " << spec_.mountpoint << ": "
                 << s;
    }
    if (absl::Status s = Wait(*pid_).status(); !s.ok()) {
      LOG(ERROR) << "Cleaning up the mount on " << spec_.mountpoint << ": "
                 << s;
    }
    if (absl::Status s = RunCommand({"/bin/umount", "-l", spec_.mountpoint});
        !s.ok()) {
      LOG(ERROR) << "Cleaning up the mount on " << spec_.mountpoint << ": "
                 << s;
    }
  }
  if (absl::Status s = syscalls::unlink(log_path_); !s.ok()) {
    LOG(ERROR) << "Cleaning up the mount on " << spec_.mountpoint << ": " << s;
  }
}

absl::StatusOr<std::unique_ptr<DaemonMount> absl_nonnull> DaemonMount::Spawn(
    DaemonSpec spec) {
  std::string log_path = "/tmp/daemon-XXXXXX";
  ASSIGN_OR_RETURN(FileDescriptor log, syscalls::mkstemp(log_path));
  absl::Cleanup remove_log = [&log_path] {
    syscalls::unlink(log_path).IgnoreError();
  };
  // With log_to_socket the daemon's output goes to a socket whose other end
  // this object keeps (CloseLog); the file stays empty.
  FileDescriptor log_reader;
  FileDescriptor log_writer;
  if (spec.log_to_socket) {
    ASSIGN_OR_RETURN(auto ends, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    log_reader = std::move(ends.first);
    log_writer = std::move(ends.second);
  }
  const FileDescriptor &daemon_output = spec.log_to_socket ? log_writer : log;
  ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
  if (pid == 0) {
    if (!syscalls::dup2(daemon_output, STDOUT_FILENO).ok() ||
        !syscalls::dup2(daemon_output, STDERR_FILENO).ok() ||
        (!spec.root.empty() &&
         (!syscalls::chroot(spec.root).ok() || !syscalls::chdir("/").ok()))) {
      syscalls::_exit(kExitSetupFailed);
    }
    syscalls::execv(spec.program, spec.argv).IgnoreError();
    syscalls::_exit(kExitExecFailed);
  }
  std::move(remove_log).Cancel();
  return std::unique_ptr<DaemonMount>(new DaemonMount(
      std::move(spec), pid, std::move(log_path), std::move(log_reader)));
}

absl::StatusOr<std::unique_ptr<DaemonMount> absl_nonnull> DaemonMount::Start(
    DaemonSpec spec) {
  // The table is opened, not read, before the daemon starts: the open records
  // the table's event count, so a mount that happens after it is reported by
  // the poll in WaitForMount, whatever the daemon does in between. That
  // ordering is what makes the wait race-free.
  ASSIGN_OR_RETURN(FileDescriptor mounts,
                   syscalls::open("/proc/self/mounts", O_RDONLY));
  ASSIGN_OR_RETURN(std::unique_ptr<DaemonMount> daemon, Spawn(std::move(spec)));
  return AwaitServing(std::move(daemon), mounts);
}

absl::StatusOr<std::unique_ptr<DaemonMount> absl_nonnull>
DaemonMount::AwaitServing(std::unique_ptr<DaemonMount> absl_nonnull daemon,
                          const FileDescriptor &mounts) {
  ASSIGN_OR_RETURN(pid_t pid, daemon->Running());
  ASSIGN_OR_RETURN(FileDescriptor pidfd, syscalls::pidfd_open(pid));
  ASSIGN_OR_RETURN(MountWait waited,
                   WaitForMount(mounts, pidfd, daemon->spec_.mountpoint,
                                daemon->spec_.type));
  if (waited == MountWait::kMounted) {
    // The mount is in the table before the daemon serves it, from
    // fs/fuse/inode.c:fuse_fill_super, which sends FUSE_INIT without waiting
    // for its answer (Linux v7.3-rc7).
    RETURN_IF_ERROR(StatTopmostRoot(daemon->spec_.mountpoint));
    return daemon;
  }
  ASSIGN_OR_RETURN(int wait_status, Wait(pid));
  daemon->pid_.reset();
  return daemon->DaemonEnded(
      wait_status, absl::StrCat("without mounting ", daemon->spec_.mountpoint));
}

absl::StatusOr<pid_t> DaemonMount::Running() const {
  if (!pid_.has_value()) {
    return FailedPreconditionErrorBuilder()
           << "The daemon of " << spec_.mountpoint
           << " was already unmounted or crashed";
  }
  return *pid_;
}

absl::Status DaemonMount::Alive() const {
  ASSIGN_OR_RETURN(pid_t pid, Running());
  ASSIGN_OR_RETURN(syscalls::WaitIdResult ended,
                   syscalls::waitid(pid, WEXITED | WNOHANG | WNOWAIT));
  if (ended.pid == 0) return absl::OkStatus();
  // The wait status waitpid(2) would have stored (wait(2)): the exit status in
  // the second byte, or the signal in the low seven bits.
  constexpr int kExitStatusShift = 8;
  constexpr int kSignalMask = 0x7f;
  int wait_status = ended.code == CLD_EXITED ? ended.status << kExitStatusShift
                                             : ended.status & kSignalMask;
  return DaemonEnded(wait_status, "before the check that it was running");
}

absl::Status DaemonMount::DaemonEnded(int wait_status,
                                      std::string_view when) const {
  absl::StatusOr<std::string> log = Log();
  return InternalErrorBuilder()
         << "The daemon of " << spec_.mountpoint << " "
         << DescribeWaitStatus(wait_status) << " " << when << "; its stderr: "
         << (log.ok() ? *log : absl::StrCat("unreadable (", log.status(), ")"));
}

absl::Status DaemonMount::Unmount() {
  ASSIGN_OR_RETURN(pid_t pid, Running());
  RETURN_IF_ERROR(RunCommand({"/bin/umount", spec_.mountpoint}));
  ASSIGN_OR_RETURN(int wait_status, Wait(pid));
  pid_.reset();
  if (!WIFEXITED(wait_status) || WEXITSTATUS(wait_status) != 0) {
    return DaemonEnded(wait_status, "at unmount");
  }
  return absl::OkStatus();
}

absl::Status DaemonMount::Kill() const {
  ASSIGN_OR_RETURN(pid_t pid, Running());
  return syscalls::kill(pid, SIGKILL);
}

absl::Status DaemonMount::Stop() const {
  ASSIGN_OR_RETURN(pid_t pid, Running());
  RETURN_IF_ERROR(syscalls::kill(pid, SIGSTOP));
  return syscalls::waitid(pid, WSTOPPED).status();
}

absl::Status DaemonMount::Continue() const {
  ASSIGN_OR_RETURN(pid_t pid, Running());
  return syscalls::kill(pid, SIGCONT);
}

absl::StatusOr<int> DaemonMount::Reap() {
  ASSIGN_OR_RETURN(pid_t pid, Running());
  ASSIGN_OR_RETURN(int wait_status, Wait(pid));
  pid_.reset();
  return wait_status;
}

absl::Status DaemonMount::Crash() {
  RETURN_IF_ERROR(Kill());
  RETURN_IF_ERROR(Reap().status());
  return RunCommand({"/bin/umount", "-l", spec_.mountpoint});
}

absl::StatusOr<std::string> DaemonMount::Log() const {
  return ReadFileToString(log_path_);
}

absl::Status StatTopmostRoot(std::string_view mountpoint) {
  // A walk of "/" starts at the process's root dentry and stops there
  // (fs/namei.c:path_init and nd_jump_root; link_path_walk returns at once
  // when nothing follows the slashes), so it never enters a mount stacked on
  // that root. ".." from the root stays at it, but through step_into and so
  // handle_mounts, which follows the mounts on it to the topmost
  // (fs/namei.c:handle_dots, follow_dotdot's in_root). Any other path ends
  // with a step into its last component, through handle_mounts too.
  // Linux v7.3-rc7.
  std::string_view walked = mountpoint == "/" ? "/.." : mountpoint;
  return syscalls::stat(walked).status();
}

}  // namespace dcfs
