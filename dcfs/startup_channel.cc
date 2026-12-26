// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/startup_channel.h"

#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <ctime>
#include <string>
#include <string_view>
#include <utility>

#include "absl/log/log.h"
#include "absl/status/status.h"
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

// Everything the reporting end sends, until it closes.
absl::StatusOr<std::string> ReadReport(const FileDescriptor &fd) {
  std::string bytes;
  char buf[4096];
  while (true) {
    ASSIGN_OR_RETURN(size_t n, syscalls::read(fd, buf, sizeof(buf)));
    if (n == 0) return bytes;
    bytes.append(buf, n);
  }
}

// All of `bytes` on the channel: a stream socket may take less than it is
// given. MSG_NOSIGNAL: a wrapper that is gone is a status, not a signal.
absl::Status SendAll(const FileDescriptor &channel, std::string_view bytes) {
  while (!bytes.empty()) {
    ASSIGN_OR_RETURN(size_t sent, syscalls::send(channel, bytes.data(),
                                                 bytes.size(), MSG_NOSIGNAL));
    bytes.remove_prefix(sent);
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

StartupReporter::StartupReporter(FileDescriptor channel)
    : channel_(std::move(channel)) {}

void StartupReporter::Warn(std::string_view warning) {
  if (!pending()) return;
  if (absl::Status sent = SendAll(channel_, EncodeStartupWarning(warning));
      !sent.ok()) {
    LOG(ERROR) << "Could not send a warning to the waiting wrapper: " << sent;
  }
}

absl::Status StartupReporter::Ready() {
  if (!pending()) return absl::OkStatus();
  absl::Status sent = Report({.ready = true, .message = ""});
  // A wrapper that is gone has nobody to tell; the daemon serves on. Linux
  // v6.12.122, v6.18.68 and v7.3.9 alike: net/unix/af_unix.c:
  // unix_stream_sendmsg gives EPIPE once unix_release_sock set the shutdown;
  // unix_release_sock sets ECONNRESET with data unread, which a send waiting
  // for room finds (net/core/sock.c:sock_alloc_send_pskb: sock_error first).
  //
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
                                  .message = message});
      !sent.ok()) {
    // The wrapper learns nothing, or half: the daemon's log has what was lost.
    LOG(ERROR) << "Could not tell the waiting wrapper that the start failed ("
               << message << "): " << sent;
  }
}

absl::Status StartupReporter::Report(const StartupReport &report) {
  absl::Status sent = SendAll(channel_, EncodeStartupReport(report));
  if (absl::Status closed = channel_.Close(); !closed.ok()) {
    LOG(ERROR) << "Could not close the startup channel: " << closed;
  }
  return sent;
}

namespace {

// The wrapper's half of the fork: the daemon's report, then the wrapper's
// exit status (its message, if any, on stderr).
int AwaitReportAndExit(FileDescriptor parent_end, pid_t child) {
  absl::StatusOr<std::string> bytes = ReadReport(parent_end);
  if (!bytes.ok()) {
    // The wrapper installs no signal handler, so no EINTR, and it never
    // sends, so no ECONNRESET (which the daemon's close sets only with data
    // left in its own receive queue: Linux v7.3-rc7
    // net/unix/af_unix.c:unix_release_sock): no cause is known. Whatever
    // failed, the read is no report: the daemon may be serving, so it is
    // neither said to have exited nor waited for.
    // Pinned: UnixSocketFactsTest.OnlyAPeerThatLeftDataUnreadResets
    LOG(ERROR) << "Could not read the startup report of dcfs (process " << child
               << "): " << bytes.status();
    return kMountExitFailure;
  }
  StartupReport report = DecodeStartupReport(*bytes);
  for (const std::string &warning : report.warnings) LOG(WARNING) << warning;
  if (report.ready) return 0;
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

absl::StatusOr<StartupReporter> ForkDaemon() {
  ASSIGN_OR_RETURN(auto channel, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  auto &[parent_end, child_end] = channel;
  return ForkSplit(
      [&] { return BecomeDaemon(std::move(parent_end), std::move(child_end)); },
      [&](pid_t child) -> int {
        LogIfFailed(child_end.Close(), "the close of the daemon's end");
        return AwaitReportAndExit(std::move(parent_end), child);
      });
}

}  // namespace dcfs
