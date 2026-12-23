// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/syslog_sink.h"

#include <sys/socket.h>
#include <sys/syslog.h>
#include <sys/types.h>
#include <sys/un.h>

#include <string>
#include <string_view>
#include <utility>

#include "absl/base/log_severity.h"
#include "absl/log/log_entry.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"

namespace dcfs {
namespace {

// A datagram socket connected to `path`.
absl::StatusOr<FileDescriptor> ConnectTo(std::string_view path) {
  sockaddr_un address = {};
  address.sun_family = AF_UNIX;
  // sun_path keeps its terminating NUL (unix(7)).
  if (path.size() >= sizeof(address.sun_path)) {
    return absl::InvalidArgumentError(
        absl::StrCat("the syslog socket's name is too long: ", path));
  }
  path.copy(address.sun_path, path.size());
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::socket(AF_UNIX, SOCK_DGRAM, 0));
  RETURN_IF_ERROR(syscalls::connect(
      fd, reinterpret_cast<const sockaddr &>(address), sizeof(address)))
      << "connecting to the syslog socket " << path;
  return fd;
}

}  // namespace

SyslogSink::SyslogSink(absl::LogSeverityAtLeast threshold,
                       std::string_view socket_path)
    : threshold_(threshold), pid_(syscalls::getpid()) {
  absl::StatusOr<FileDescriptor> socket = ConnectTo(socket_path);
  if (socket.ok()) {
    socket_ = *std::move(socket);
  } else {
    unreachable_ = socket.status();
  }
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
  std::string datagram =
      Format(entry.log_severity(), pid_, entry.text_message());
  // A failed send loses the line: the header says why it is not retried.
  // MSG_DONTWAIT: a logger whose queue is full (net.unix.max_dgram_qlen,
  // shared by every process that logs to it) would make a blocking send wait
  // without limit, on the daemon's only serving thread; with the logger's
  // storage on or below the mount, for ever. EAGAIN loses the line.
  syscalls::send(*socket_, datagram.data(), datagram.size(),
                 MSG_NOSIGNAL | MSG_DONTWAIT)
      .IgnoreError();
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
