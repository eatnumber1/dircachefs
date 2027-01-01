// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/syslog_sink.h"

#include <fcntl.h>
#include <linux/magic.h>
#include <linux/openat2.h>
#include <sys/socket.h>
#include <sys/statfs.h>
#include <sys/syslog.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>  // IWYU pragma: keep (STDERR_FILENO)

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/log_severity.h"
#include "absl/log/log_entry.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"

namespace dcfs {
namespace {

// Connects the datagram socket `fd` to the one at `path`, whether it was
// connected before or not (Linux v7.3-rc7,
// net/unix/af_unix.c:unix_dgram_connect), and without waiting.
// Pinned: UnixSocketFactsTest.ADatagramSocketConnectsAgainToANewPeer
absl::Status ConnectTo(const FileDescriptor &fd, std::string_view path) {
  sockaddr_un address = {};
  address.sun_family = AF_UNIX;
  // sun_path keeps its terminating NUL (unix(7)).
  if (path.size() >= sizeof(address.sun_path)) {
    return absl::InvalidArgumentError(
        absl::StrCat("the syslog socket's name is too long: ", path));
  }
  path.copy(address.sun_path, path.size());
  RETURN_IF_ERROR(syscalls::connect(
      fd, reinterpret_cast<const sockaddr &>(address), sizeof(address)))
      << "connecting to the syslog socket " << path;
  return absl::OkStatus();
}

// Whether a send failed with `sent` because no logger is connected: the
// first send after the logger's socket closed is refused, and the kernel then
// drops the connection (Linux v7.3-rc7,
// net/unix/af_unix.c:unix_dgram_sendmsg).
// Pinned: UnixSocketFactsTest.ADatagramSocketConnectsAgainToANewPeer
bool NoLoggerConnected(const absl::Status &sent) {
  int error = StatusToErrno(sent);
  return error == ECONNREFUSED || error == ENOTCONN;
}

// One datagram to the logger, which never waits. MSG_DONTWAIT: a logger whose
// queue is full (net.unix.max_dgram_qlen, shared by every process that logs
// to it) would make a blocking send wait without limit, on the daemon's only
// serving thread; with the logger's storage on or below the mount, for ever.
// EAGAIN loses the line.
absl::Status SendDatagram(const FileDescriptor &socket,
                          std::string_view datagram) {
  return syscalls::send(socket, datagram.data(), datagram.size(),
                        MSG_NOSIGNAL | MSG_DONTWAIT)
      .status();
}

}  // namespace

SyslogSink::SyslogSink(absl::LogSeverityAtLeast threshold,
                       std::string_view socket_path,
                       StandardError standard_error)
    : threshold_(threshold),
      pid_(syscalls::getpid()),
      standard_error_(standard_error),
      place_(PlaceOf(socket_path)) {
  absl::StatusOr<FileDescriptor> socket =
      // SOCK_NONBLOCK for descriptor 2 (TakeStandardError); the sink's own
      // sends never wait as it is (SendDatagram).
      syscalls::socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK, 0);
  if (!socket.ok()) {
    unreachable_ = socket.status();
    return;
  }
  socket_ = *std::move(socket);
  unreachable_ = ConnectTo(*socket_, socket_path);
  if (unreachable_.ok()) unreachable_ = TakeStandardError(*socket_);
}

absl::Status SyslogSink::TakeStandardError(const FileDescriptor &socket) const {
  if (standard_error_ == StandardError::kKept) return absl::OkStatus();
  return syscalls::dup2(socket, STDERR_FILENO);
}

absl::StatusOr<SyslogSink::Place> SyslogSink::PlaceOf(std::string_view path) {
  // /dev/log is a link where systemd is. A socket that is not there yet is
  // looked for at the name given.
  absl::StatusOr<std::string> resolved = syscalls::realpath(path);
  std::string at = resolved.ok() ? *std::move(resolved) : std::string(path);
  size_t name = at.rfind('/') + 1;
  ASSIGN_OR_RETURN(
      FileDescriptor directory,
      syscalls::openat(DirFd::kCwd, at.substr(0, name), O_PATH | O_DIRECTORY));
  ASSIGN_OR_RETURN(struct statfs fs, syscalls::fstatfs(directory));
  if (fs.f_type != TMPFS_MAGIC) {
    return FailedPreconditionErrorBuilder()
           << "the directory of the syslog socket " << path
           << " is not on tmpfs";
  }
  return Place{.directory = std::move(directory), .name = at.substr(name)};
}

absl::Status SyslogSink::ConnectAgain(const FileDescriptor &socket) {
  RETURN_IF_ERROR(place_.status());
  ASSIGN_OR_RETURN(FileDescriptor logger,
                   syscalls::openat2(
                       place_->directory, place_->name, O_PATH,
                       RESOLVE_CACHED | RESOLVE_NO_XDEV | RESOLVE_NO_SYMLINKS));
  // connect(2) has no at-form: through the descriptor's magic link.
  RETURN_IF_ERROR(ConnectTo(socket, ProcFdPath(logger)));
  return TakeStandardError(socket);
}

absl::Status SyslogSink::Deliver(const FileDescriptor &socket,
                                 std::string_view datagram) {
  absl::Status sent = SendDatagram(socket, datagram);
  // With no new logger the failed send is what is told: why the lookup failed
  // (EAGAIN: the name is not in memory) would read as a full queue.
  if (!NoLoggerConnected(sent) || !ConnectAgain(socket).ok()) return sent;
  return SendDatagram(socket, datagram);
}

bool SyslogSink::Wants(absl::LogSeverityAtLeast threshold,
                       absl::LogSeverity severity) {
  return static_cast<int>(severity) >= static_cast<int>(threshold);
}

std::string SyslogSink::Format(absl::LogSeverity severity, pid_t pid,
                               std::string_view message) {
  return absl::StrCat("<", LOG_DAEMON | SyslogPriority(severity), ">dcfs[", pid,
                      "]: ", message);
}

void SyslogSink::Send(const absl::LogEntry &entry) {
  if (!socket_.has_value() || !Wants(threshold_, entry.log_severity())) return;
  const FileDescriptor &socket = *socket_;
  // Lines lost earlier are told first, once: the count is taken, and put
  // back if the notice itself cannot be sent. Two threads cannot both tell
  // it: the one that finds the count zero has nothing to tell.
  uint64_t lost = lost_.exchange(0);
  if (lost > 0) {
    absl::Status told = Deliver(
        socket,
        Format(absl::LogSeverity::kWarning, pid_,
               absl::StrCat(
                   lost, lost == 1 ? " log line was" : " log lines were",
                   " lost, the last failure: ",
                   ErrnoToStatus(last_errno_.load(), "send to the logger"))));
    if (!told.ok()) Lose(lost, told);
  }
  absl::Status sent =
      Deliver(socket, Format(entry.log_severity(), pid_, entry.text_message()));
  if (!sent.ok()) Lose(1, sent);
}

void SyslogSink::Lose(uint64_t lines, const absl::Status &why) {
  // The errno first: whoever sees the count then sees an errno, not zero.
  last_errno_.store(StatusToErrno(why));
  lost_.fetch_add(lines);
}

int SyslogPriority(absl::LogSeverity severity) {
  switch (severity) {
    case absl::LogSeverity::kInfo:
      return LOG_INFO;
    case absl::LogSeverity::kWarning:
      return LOG_WARNING;
    case absl::LogSeverity::kError:
      return LOG_ERR;
    case absl::LogSeverity::kFatal:
      return LOG_CRIT;
    default:
      return LOG_ERR;
  }
}

}  // namespace dcfs
