// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/startup_channel.h"

#include <fcntl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <ctime>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/fork_split.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "dcfs/exit_status.h"
#include "dcfs/mount_dcfs.h"

namespace dcfs {
namespace {

// What waitpid's `wait_status` says, for the message of a daemon that died
// before reporting.
std::string DescribeWaitStatus(int wait_status) {
  if (WIFSIGNALED(wait_status)) {
    return absl::StrCat("killed by signal ", WTERMSIG(wait_status));
  }
  return absl::StrCat("exit status ", WEXITSTATUS(wait_status));
}

// Everything the reporting end sends, until it closes: its bytes, and the
// mount that came with them (no descriptor if none did).
struct Received {
  std::string bytes;
  FileDescriptor mount;
};
// What one receive takes. Any size works: a longer report takes more receives.
constexpr size_t kReceiveSize = 4096;
absl::StatusOr<Received> ReadReport(const FileDescriptor &fd) {
  Received received;
  std::array<char, kReceiveSize> buf{};
  while (true) {
    ASSIGN_OR_RETURN(
        syscalls::ReceivedMessage message,
        syscalls::recvmsg(fd, std::as_writable_bytes(std::span(buf)),
                          /*max_fds=*/1));
    if (message.size == 0) return received;
    received.bytes.append(buf.data(), message.size);
    if (!message.fds.empty()) received.mount = std::move(message.fds.front());
  }
}

// All of `bytes` on the channel, `mount`, if it is a descriptor, with the
// first: a stream socket may take less than it is given. A wrapper that is
// gone is a status, not a signal (syscalls::sendmsg).
absl::Status SendAll(const FileDescriptor &channel, std::string_view bytes,
                     const FileDescriptor &mount = FileDescriptor()) {
  std::array<const FileDescriptor *, 1> with = {&mount};
  std::span<const FileDescriptor *const> fds;
  if (mount.valid()) fds = with;
  while (!bytes.empty()) {
    ASSIGN_OR_RETURN(
        size_t sent,
        syscalls::sendmsg(channel, std::as_bytes(std::span(bytes)), fds));
    bytes.remove_prefix(sent);
    fds = {};
  }
  return absl::OkStatus();
}

// The daemon's own half of the fork: its own session, no controlling
// terminal, nothing held on the directory the wrapper ran in, stdio on
// /dev/null (a daemon that kept the wrapper's pipes open would keep
// whatever waits for the wrapper's output waiting too).
absl::Status DetachDaemon() {
  RETURN_IF_ERROR(syscalls::setsid().status());
  RETURN_IF_ERROR(syscalls::chdir("/"));
  ASSIGN_OR_RETURN(FileDescriptor null,
                   BackingOpenat(DirFd::kCwd, "/dev/null", O_RDWR));
  for (int fd : {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO}) {
    RETURN_IF_ERROR(syscalls::dup2(null, fd));
  }
  return absl::OkStatus();
}

}  // namespace

absl::Status AttachMount(FileDescriptor mount, MountPoint at) {
  return absl::StatusBuilder(syscalls::move_mount(
             mount, "", at.directory, "",
             MOVE_MOUNT_F_EMPTY_PATH | MOVE_MOUNT_T_EMPTY_PATH))
         << "attaching the mount at " << at.path;
}

StartupReporter::StartupReporter(FileDescriptor channel)
    : channel_(std::move(channel)) {}

void StartupReporter::Warn(std::string_view warning) {
  if (!pending()) return;
  if (absl::Status sent = SendAll(channel_, EncodeStartupWarning(warning));
      !sent.ok()) {
    LOG(ERROR) << "Could not send a warning to the waiting wrapper: " << sent;
  }
}

absl::Status StartupReporter::Ready(FileDescriptor mount) {
  if (!pending()) return absl::OkStatus();
  absl::Status sent = Report({.ready = true, .message = ""}, std::move(mount));
  // A wrapper that is gone has nobody to tell, and the mount went with its last
  // descriptor. Linux v6.12.122, v6.18.68 and v7.3.9 alike: EPIPE once
  // net/unix/af_unix.c:unix_release_sock set the shutdown, and ECONNRESET with
  // data unread, which a send waiting for room finds
  // (net/core/sock.c:sock_alloc_send_pskb).
  // Pinned: StartupReporterTest.AWrapperThatIsGoneIsNotFatal
  // Pinned: StartupReporterTest.AWrapperThatClosedWithTheWarningUnreadIsGone
  // Read, not pinned: ECONNRESET of a send waiting for room (no test can
  // tell that a send waits without a time)
  int error = StatusToErrno(sent);
  return (error == EPIPE || error == ECONNRESET) ? absl::OkStatus() : sent;
}

void StartupReporter::Fail(const absl::Status &status) {
  if (!pending()) return;
  std::string message = status.ToString();
  if (absl::Status sent = Report({.ready = false,
                                  .exit_status = ExitStatusFor(status),
                                  .message = message},
                                 FileDescriptor());
      !sent.ok()) {
    // The wrapper learns nothing, or half: the daemon's log has what was lost.
    LOG(ERROR) << "Could not tell the waiting wrapper that the start failed ("
               << message << "): " << sent;
  }
}

absl::Status StartupReporter::Report(const StartupReport &report,
                                     FileDescriptor mount) {
  absl::Status sent = SendAll(channel_, EncodeStartupReport(report), mount);
  if (mount.valid()) {
    LogIfFailed(mount.Close(), "the close of the daemon's copy of its mount");
  }
  if (absl::Status closed = channel_.Close(); !closed.ok()) {
    LOG(ERROR) << "Could not close the startup channel: " << closed;
  }
  return sent;
}

namespace {

// Waits for the daemon's exit after a start that failed with its mount made,
// so that the next start finds the cache free. The daemon ends by itself: no
// descriptor of the mount is left, so its device is gone. ECHILD: it is gone
// already (below).
void WaitForExit(pid_t child) {
  int wait_status = 0;
  LogIfFailed(
      OkIfErrno(syscalls::waitpid(child, &wait_status, 0).status(), ECHILD),
      "the wait for the daemon's exit");
}

// The wrapper's half of the fork: the daemon's report, the attach of its
// mount, then the wrapper's exit status (its message, if any, on stderr).
int AwaitReportAndExit(FileDescriptor parent_end, MountPoint at, pid_t child) {
  absl::StatusOr<Received> received = ReadReport(parent_end);
  // A mount sent and not read goes with this end.
  LogIfFailed(parent_end.Close(), "the close of the startup channel");
  if (!received.ok()) {
    // The wrapper installs no signal handler, so no EINTR, and it never
    // sends, so no ECONNRESET (which the daemon's close sets only with data
    // left in its own receive queue: Linux v7.3-rc7
    // net/unix/af_unix.c:unix_release_sock); its descriptors run out
    // (DataLoss) only under a limit of a few. Whatever failed, the read is no
    // report: it is not said how the daemon ended.
    // Pinned: UnixSocketFactsTest.OnlyAPeerThatLeftDataUnreadResets
    LOG(ERROR) << "Could not read the startup report of dcfs (process " << child
               << "): " << received.status();
    WaitForExit(child);
    return kMountExitFailure;
  }
  StartupReport report = DecodeStartupReport(received->bytes);
  for (const std::string &warning : report.warnings) LOG(WARNING) << warning;
  if (report.ready) {
    absl::Status attached =
        AttachMount(std::move(received->mount), std::move(at));
    if (attached.ok()) return 0;
    LOG(ERROR) << attached;
    WaitForExit(child);
    return ExitStatusFor(attached);
  }
  if (!report.unreported) {
    LOG(ERROR) << report.message;
    return report.exit_status;
  }

  // Died without a word: say how. ECHILD when whoever ran the wrapper
  // ignores SIGCHLD: the ignore survives execve (Linux v7.3-rc7
  // kernel/signal.c:flush_signal_handlers keeps SIG_IGN), and the daemon is
  // then reaped as it exits (kernel/signal.c:do_notify_parent, autoreap).
  // Pinned: IgnoredSignalFactsTest.AnIgnoreSurvivesExecveAndAHandlerDoesNot
  // Pinned: IgnoredSignalFactsTest.AnIgnoredSigchldLeavesNoChildToWaitFor
  int wait_status = 0;
  absl::StatusOr<pid_t> waited = syscalls::waitpid(child, &wait_status, 0);
  if (!waited.ok()) {
    LOG(ERROR) << report.message << " (how is unknown: " << waited.status()
               << ")";
    return report.exit_status;
  }
  LOG(ERROR) << report.message << " (" << DescribeWaitStatus(wait_status)
             << ")";
  return report.exit_status;
}

// The daemon's half: it holds the reporting end.
absl::StatusOr<StartupReporter> BecomeDaemon(FileDescriptor parent_end,
                                             FileDescriptor child_end) {
  LogIfFailed(parent_end.Close(), "the close of the wrapper's end");
  StartupReporter reporter(std::move(child_end));
  // A daemon that cannot detach says so through the channel, like any other
  // failure to start.
  if (absl::Status detached = DetachDaemon(); !detached.ok()) {
    reporter.Fail(detached);
    return detached;
  }
  return reporter;
}

}  // namespace

absl::StatusOr<StartupReporter> ForkDaemon(MountPoint &at) {
  ASSIGN_OR_RETURN(auto channel, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  auto &[parent_end, child_end] = channel;
  return ForkSplit(
      [&] { return BecomeDaemon(std::move(parent_end), std::move(child_end)); },
      [&](pid_t child) -> int {
        LogIfFailed(child_end.Close(), "the close of the daemon's end");
        return AwaitReportAndExit(std::move(parent_end), std::move(at), child);
      });
}

}  // namespace dcfs
