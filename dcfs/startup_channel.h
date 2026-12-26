// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_STARTUP_CHANNEL_H_
#define DCFS_STARTUP_CHANNEL_H_

// How mount.dcfs daemonizes and learns that the daemon is serving (phase 15,
// decision 13; docs/design.md "Daemonization"). ForkDaemon forks before any
// thread, the database or the mount exists. The child becomes the daemon
// (new session, working directory "/", stdio on /dev/null) and holds the
// reporting end of a socket pair; the parent waits on the other end for the
// daemon's StartupReport and exits with the status the wrapper exits with.
// So the wrapper returns only once dcfs answered FUSE_INIT ("ready") or a
// failure, with its message, is known.

#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "dcfs/mount_dcfs.h"

namespace dcfs {

// The daemon's end. Default-constructed it is inert (a foreground run has no
// one to tell). Reports at most once, then closes its end, so the waiting
// wrapper sees the end of the report.
class StartupReporter {
 public:
  StartupReporter() = default;
  explicit StartupReporter(FileDescriptor channel);

  // Nobody has been told yet.
  bool pending() const { return channel_.valid(); }
  // Has the waiting wrapper print `warning` on its standard error, mount(8)'s,
  // and leaves the report pending: for what the daemon's own log cannot say
  // (its log is lost). No-op unless pending.
  void Warn(std::string_view warning);
  // "Ready": dcfs answered FUSE_INIT. No-op unless pending. A wrapper that is
  // gone is no failure (the daemon serves on); any other failure to tell it,
  // which leaves a wrapper that lives and waits, is returned.
  absl::Status Ready();
  // The start failed with `status`: its message and ExitStatusFor. No-op
  // unless pending (a failure after "ready" is the daemon's own to log).
  void Fail(const absl::Status &status);

 private:
  // The one report: sent whole, then the channel closed (a failed close is
  // logged). The status of the send.
  absl::Status Report(const StartupReport &report);

  FileDescriptor channel_;
};

// Forks; see the top of this file. Returns the daemon's (child's) reporter,
// in the child only: the parent exits with the wrapper's status once it has
// the report and never returns (one process returns through the callers, see
// fork_split.h). A failure to fork or to make the channel is returned, in the
// one process there is.
absl::StatusOr<StartupReporter> ForkDaemon();

}  // namespace dcfs

#endif  // DCFS_STARTUP_CHANNEL_H_
