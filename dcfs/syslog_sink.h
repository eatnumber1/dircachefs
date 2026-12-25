// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_SYSLOG_SINK_H_
#define DCFS_SYSLOG_SINK_H_

// Sends every message dcfs logs to the local syslog daemon (phase 15: the one
// log path of a daemonized dcfs, as for gocryptfs or ntfs-3g; under systemd
// the journal attributes each message to dcfs's mount unit). Register it with
// absl::AddLogSink after absl::InitializeLog.
//
// Through a datagram socket the sink connects to the logger's socket when it
// is made, before the mount, and holds: after its mount the daemon resolves
// no path (docs/rules/design/fds-never-paths.md), and with the logger's socket
// under the mount a path would be a request to the daemon itself. Not
// syslog(3): glibc connects by path at the first message, and again after any
// failed send (glibc 2.41, misc/syslog.c: __vsyslog_internal calls
// openlog_internal while not connected, and closelog_internal then
// openlog_internal when __send fails; openlog without LOG_NDELAY does not
// connect); and its timestamp, localtime_r, reads /etc/localtime the first
// time. A line that cannot be sent is lost, and the socket is never connected
// again. The sink counts the lines it wanted and lost, and the errno of the
// last failure; the next send that works is preceded by one WARNING datagram
// that says how many were lost and that failure (whatever the threshold), and
// the count goes back to zero once that datagram was sent. The sink cannot
// log its own failure through itself, and takes no lock: a send never waits. A
// socket-activated journald keeps its socket across its restart (systemd holds
// it), so a connected sender goes on delivering; a logger that is not
// socket-activated (rsyslog, busybox syslogd) binds a new socket when it
// restarts, and gets nothing more from this daemon. A send never waits: a
// logger whose queue is full loses the line (MSG_DONTWAIT), since the daemon
// logs on its only serving thread. Datagram only: the stream /dev/log of old
// syslogds, which glibc falls back to, is not served.

#include <sys/types.h>

#include <atomic>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "absl/base/log_severity.h"
#include "absl/log/log_entry.h"
#include "absl/log/log_sink.h"
#include "absl/status/status.h"
#include "dcfs/fd.h"

namespace dcfs {

// Where syslog daemons take messages (syslog(3)'s _PATH_LOG).
inline constexpr std::string_view kLogSocket = "/dev/log";

class SyslogSink final : public absl::LogSink {
 public:
  // Connects to the logger's datagram socket at `socket_path`, under the
  // identity "dcfs" of this process (the daemon: made after the fork). Only
  // messages at or above `threshold` are sent: the daemon's one logging knob,
  // the configured stderrthreshold (WARNING by default), governs syslog. If
  // the socket cannot be reached now, every line is lost (unreachable()).
  explicit SyslogSink(absl::LogSeverityAtLeast threshold,
                      std::string_view socket_path = kLogSocket);
  void Send(const absl::LogEntry &entry) override;

  // Whether a message of `severity` is sent at `threshold`.
  static bool Wants(absl::LogSeverityAtLeast threshold,
                    absl::LogSeverity severity);

  // Why the logger's socket was not reached, or OK.
  const absl::Status &unreachable() const { return unreachable_; }

  // The datagram for `message` at `severity` from process `pid`, as syslog(3)
  // makes it but without the timestamp, which the logger adds on receipt
  // (journald, rsyslog and busybox syslogd do): "<PRI>dcfs[PID]: MESSAGE",
  // PRI being LOG_DAEMON with SyslogPriority(severity).
  static std::string Format(absl::LogSeverity severity, pid_t pid,
                            std::string_view message);

 private:
  // `lines` more are lost, the last for the reason `why`.
  void Lose(uint64_t lines, const absl::Status &why);

  absl::LogSeverityAtLeast threshold_;
  pid_t pid_;
  std::optional<FileDescriptor> socket_;  // none: the logger was not reached
  absl::Status unreachable_;
  // The lines wanted and not sent, and the errno of the last failure (0: none
  // yet): atomics, since a send never waits for a lock.
  std::atomic<uint64_t> lost_{0};
  std::atomic<int> last_errno_{0};
};

// The syslog(3) priority for an Abseil severity.
int SyslogPriority(absl::LogSeverity severity);

}  // namespace dcfs

#endif  // DCFS_SYSLOG_SINK_H_
