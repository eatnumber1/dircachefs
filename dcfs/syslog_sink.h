// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_SYSLOG_SINK_H_
#define DCFS_SYSLOG_SINK_H_

// Sends every message dcfs logs to the local syslog daemon (phase 15: the one
// log path of a daemonized dcfs, as for gocryptfs or ntfs-3g; under systemd
// the journal attributes each message to dcfs's mount unit). Register it with
// absl::AddLogSink after absl::InitializeLog.
//
// The sink connects a datagram socket to the logger's when it is made, before
// the mount, and holds it: after its mount the daemon resolves no path
// (docs/rules/design/fds-never-paths.md), and with the logger's socket under
// the mount a path would be a request to the daemon itself. Not syslog(3):
// glibc connects by path at the first message, and again after any failed send
// (glibc 2.41, misc/syslog.c: __vsyslog_internal calls openlog_internal while
// not connected, and closelog_internal then openlog_internal when __send
// fails; openlog without LOG_NDELAY does not connect); and its timestamp,
// localtime_r, reads /etc/localtime the first time.
//
// A logger that is not socket-activated (rsyslog, busybox syslogd) binds a new
// socket when it restarts. So the sink also holds the directory of the
// logger's socket, and when a send finds the logger's socket closed, or none
// connected, it opens the socket's name in that directory, connects to what it
// opened by descriptor, and sends the line once more. That is one attempt for
// each line and no timer: while no logger is there each line is lost. A
// logger that starts after dcfs is reached the same way. (A socket-activated
// journald keeps its socket across its restart: systemd holds it.) Not reached
// again: a logger whose directory was replaced, and one whose directory is
// not on tmpfs, as /dev and /run are.
//
// Nothing here waits, since the daemon logs on its only serving thread. A
// logger whose queue is full loses the line (MSG_DONTWAIT). The lookup of the
// name takes only what the kernel has in memory (RESOLVE_CACHED), crosses no
// mount and follows no link, and on tmpfs nothing behind it is a disk or
// another daemon.
//
// The sink counts the lines it wanted and lost, and the errno of the last
// failure; the next send that works is preceded by one WARNING datagram that
// says how many were lost and that failure (whatever the threshold), and the
// count goes back to zero once that datagram was sent. The sink cannot log its
// own failure through itself, and takes no lock. Datagram only: the stream
// /dev/log of old syslogds, which glibc falls back to, is not served.
//
// The daemon also has the sink take descriptor 2 (StandardError::kToLogger),
// so that what glibc, libc++ or a library writes there, at an abort above all,
// is in the log: descriptor 2 becomes the socket, and each write(2) is one
// datagram. Such a datagram has no "<PRI>" and no "dcfs[PID]:", so the logger
// files it under a priority and a name of its own choosing. The socket is
// O_NONBLOCK, so a write to a full logger fails (EAGAIN) instead of waiting,
// and such a line is not counted as lost. Both numbers name one open file, so
// descriptor 2 is connected again when a send of the sink's connects again,
// and not before: after a logger's restart, what is written to it is lost
// until the daemon has logged a line. With no logger it stays what it was
// (/dev/null) until the sink first reaches one.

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
#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace dcfs {

// Where syslog daemons take messages (syslog(3)'s _PATH_LOG).
inline constexpr std::string_view kLogSocket = "/dev/log";

class SyslogSink final : public absl::LogSink {
 public:
  // What the sink does with descriptor 2: leaves it, or makes it the socket.
  enum class StandardError { kKept, kToLogger };

  // Connects to the logger's datagram socket at `socket_path`, under the
  // identity "dcfs" of this process (the daemon: made after the fork). Only
  // messages at or above `threshold` are sent: the daemon's one logging knob,
  // the configured stderrthreshold (WARNING by default), governs syslog. If
  // the socket cannot be reached now (unreachable()), lines are lost until a
  // logger is there.
  explicit SyslogSink(absl::LogSeverityAtLeast threshold,
                      std::string_view socket_path = kLogSocket,
                      StandardError standard_error = StandardError::kKept);
  void Send(const absl::LogEntry &entry) override;

  // Whether a message of `severity` is sent at `threshold`.
  static bool Wants(absl::LogSeverityAtLeast threshold,
                    absl::LogSeverity severity);

  // Why the logger's socket was not reached when the sink was made, or OK.
  const absl::Status &unreachable() const { return unreachable_; }

  // The datagram for `message` at `severity` from process `pid`, as syslog(3)
  // makes it but without the timestamp, which the logger adds on receipt
  // (journald, rsyslog and busybox syslogd do): "<PRI>dcfs[PID]: MESSAGE",
  // PRI being LOG_DAEMON with SyslogPriority(severity).
  static std::string Format(absl::LogSeverity severity, pid_t pid,
                            std::string_view message);

 private:
  // Where the logger binds its socket: a directory on tmpfs, and the name.
  struct Place {
    FileDescriptor directory;
    std::string name;
  };

  // The place of the socket at `path`, which need not be there now, or an
  // error if its directory is not on tmpfs.
  static absl::StatusOr<Place> PlaceOf(std::string_view path);

  // Gives descriptor 2 to the connected `socket`, if the sink is to have it.
  absl::Status TakeStandardError(const FileDescriptor &socket) const;

  // Connects `socket` to the socket now at place_.
  absl::Status ConnectAgain(const FileDescriptor &socket);

  // Sends one datagram, connecting again if the logger's socket is closed.
  absl::Status Deliver(const FileDescriptor &socket, std::string_view datagram);

  // `lines` more are lost, the last for the reason `why`.
  void Lose(uint64_t lines, const absl::Status &why);

  absl::LogSeverityAtLeast threshold_;
  pid_t pid_;
  StandardError standard_error_;
  std::optional<FileDescriptor> socket_;  // none: socket(2) failed
  absl::StatusOr<Place> place_;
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
