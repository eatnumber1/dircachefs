// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_DAEMON_MOUNT_H_
#define TEST_QEMU_GUEST_DAEMON_MOUNT_H_

// The daemon of a file system in a guest test, and the mount it makes. Nothing
// here waits for a time: the mount is awaited on the mount table and the
// daemon's exit. dcfs's own is in dcfs_mount.h.

#include <sys/types.h>

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "test/qemu/guest/guest.h"  // IWYU pragma: export

namespace dcfs {

// The daemon of a file system, and the mount it makes.
struct DaemonSpec {
  std::string program;            // an absolute path
  std::vector<std::string> argv;  // argv[0] included
  // The mount's type, as the mount table names it ("fuse.<subtype>").
  std::string type;
  std::string mountpoint;  // an existing directory
  // A directory the daemon runs chrooted at, or empty for none. `program` and
  // `argv` are then as seen from it; `mountpoint` is not.
  std::string root = {};
  // The daemon's stdout and stderr are a socket whose other end the
  // DaemonMount keeps, unread, until CloseLog(): then its later log lines are
  // writes to a socket with no reader (EPIPE, and SIGPIPE), as when
  // `daemon | tee` loses its tee. Log() then reads nothing.
  bool log_to_socket = false;
};

// A running file system daemon (in the foreground, a child of the test) and its
// mount. dcfs's is StartDcfsMount()'s (dcfs_mount.h).
class DaemonMount {
 public:
  // Starts the daemon, which must stay in the foreground, and returns once the
  // mount is in the table and the daemon answers a stat of it. If the daemon
  // exits first, the error carries its exit and its stderr.
  static absl::StatusOr<std::unique_ptr<DaemonMount> absl_nonnull> Start(
      DaemonSpec spec);

  // A mount that was not Unmount()ed or Crash()ed has its daemon killed and
  // reaped, so a failed test leaves no process behind.
  ~DaemonMount();
  DaemonMount(const DaemonMount &) = delete;
  DaemonMount &operator=(const DaemonMount &) = delete;
  DaemonMount(DaemonMount &&) = delete;
  DaemonMount &operator=(DaemonMount &&) = delete;

  // `umount` of the mountpoint, then waits for the daemon to exit; its exit
  // status must be 0. An error if the daemon is already gone.
  absl::Status Unmount();

  // SIGKILLs the daemon and returns at once: it is not waited for, so what
  // notices the death (the umount helper's lock, the next start) can be
  // observed while the daemon is still exiting. Crash() or Reap() finishes the
  // job.
  absl::Status Kill() const;

  // SIGSTOPs the daemon and returns once it has stopped (waitid(2) with
  // WSTOPPED): it serves nothing until Continue().
  absl::Status Stop() const;
  // SIGCONTs a daemon Stop() stopped.
  absl::Status Continue() const;

  // Waits for the daemon to exit (after Kill()) and reaps it, leaving the mount
  // as it is: for a test that unmounts the dead mount itself. Its wait status.
  absl::StatusOr<int> Reap();

  // The daemon's pid, or an error once it has been reaped.
  absl::StatusOr<pid_t> Running() const;

  // OK if the daemon has not exited. Running() only says it was not reaped
  // by this object; a daemon that died is a zombie until then, and this finds
  // it: an error naming how it ended and its stderr. Does not reap it, so
  // Unmount(), Crash() and Reap() still work after it.
  absl::Status Alive() const;

  // SIGKILLs the daemon, waits for it and detaches the dead mount (`umount
  // -l`): the daemon dies at an arbitrary point of whatever it was doing. An
  // error if the daemon is already gone.
  absl::Status Crash();

  // Closes this end of the daemon's log socket (DaemonSpec::log_to_socket).
  absl::Status CloseLog();

  // What the daemon wrote to stdout and stderr so far.
  absl::StatusOr<std::string> Log() const;

 private:
  DaemonMount(DaemonSpec spec, pid_t pid, std::string log_path,
              FileDescriptor log_reader);

  static absl::StatusOr<std::unique_ptr<DaemonMount> absl_nonnull> Spawn(
      DaemonSpec spec);
  // Returns `daemon` once it answers on its mountpoint. `mounts` is the open
  // mount table, opened before the daemon was started.
  static absl::StatusOr<std::unique_ptr<DaemonMount> absl_nonnull> AwaitServing(
      std::unique_ptr<DaemonMount> absl_nonnull daemon,
      const FileDescriptor &mounts);
  // The error for a daemon that ended as `wait_status` says `when`, with its
  // log.
  absl::Status DaemonEnded(int wait_status, std::string_view when) const;

  DaemonSpec spec_;
  std::optional<pid_t> pid_;  // empty once reaped
  std::string log_path_;
  FileDescriptor log_reader_;
};

// Stats the root of the topmost mount on `mountpoint`, an absolute path, and
// returns once that mount has answered: a FUSE mount answers only after its
// server has answered the kernel's FUSE_INIT, so this is the wait for a
// FUSE mount to be served. "/" is the process's root: its root dentry, not
// a mount stacked on it, unless the path walks into that mount.
absl::Status StatTopmostRoot(std::string_view mountpoint);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_DAEMON_MOUNT_H_
