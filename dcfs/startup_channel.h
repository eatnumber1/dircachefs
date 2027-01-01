// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_STARTUP_CHANNEL_H_
#define DCFS_STARTUP_CHANNEL_H_

// How mount.dcfs daemonizes and learns that the daemon is serving (phase 15,
// decision 13; docs/design.md "Daemonization"). ForkDaemon forks before any
// thread, the database or the mount exists. The child becomes the daemon
// (working directory "/", stdio on /dev/null; its own session is its caller's
// to make, once it resolves no more paths, since autofs lets only the mount
// helper's process group past a mount point under way) and holds the
// reporting end of a socket pair; the parent waits on the other end for the
// daemon's StartupReport and exits with the status the wrapper exits with.
// "Ready" (dcfs answered FUSE_INIT) comes with the mount, which is attached
// nowhere yet, and the wrapper attaches it as its last step (row F1453): so
// mount(8)'s exit status is the attach's, and a start that failed left
// nothing.

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "dcfs/mount_dcfs.h"

namespace dcfs {

// Where the mount goes: MOUNTPOINT, held (O_PATH) from before the daemon is
// forked, and its path for the messages.
struct MountPoint {
  FileDescriptor directory;
  std::string path;
};

// Attaches `mount`, a mount that is attached nowhere, at `at`, or on what was
// mounted over it since, as mount(2) of its path would, and lets go of both:
// a descriptor of the mount kept open would make its umount fail with EBUSY.
// It asks the mount's daemon nothing, so the daemon itself may call it. On a
// failure the mount goes with its descriptor.
// Pinned: DetachedMountFactsTest.TheAttachAsksNothingAndAKeptDescriptorIsBusy
// Pinned: DetachedMountFactsTest.AHeldMountPointIsWhatIsAttachedTo
absl::Status AttachMount(FileDescriptor mount, MountPoint at);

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
  // "Ready": dcfs answered FUSE_INIT on `mount`, which goes to the wrapper to
  // attach; this process keeps no descriptor of it, whatever is returned.
  // Reports nothing unless pending. A wrapper that is gone is no failure: the
  // mount goes with it, and the daemon finds its device gone. Any other
  // failure to tell it, which leaves a wrapper that lives and waits, is
  // returned.
  absl::Status Ready(FileDescriptor mount);
  // The start failed with `status`: its message and ExitStatusFor. No-op
  // unless pending (a failure after "ready" is the daemon's own to log).
  void Fail(const absl::Status &status);

 private:
  // The one report, with `mount` if it is a descriptor: sent whole, then the
  // mount's descriptor and the channel closed, in that order, so that the
  // wrapper, which reads to the channel's end, attaches a mount only it holds
  // (a failed close is logged). The status of the send.
  absl::Status Report(const StartupReport &report, FileDescriptor mount);

  FileDescriptor channel_;
};

// Forks; see the top of this file. The wrapper attaches the daemon's mount at
// `at`, whose copy in the daemon is the caller's still. Returns the daemon's
// (child's) reporter, in the child only: the parent exits with the wrapper's
// status once it has the report and never returns (one process returns through
// the callers, see fork_split.h). A failure to fork or to make the channel is
// returned, in the one process there is.
absl::StatusOr<StartupReporter> ForkDaemon(MountPoint &at);

}  // namespace dcfs

#endif  // DCFS_STARTUP_CHANNEL_H_
