// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_DCFS_MOUNT_H_
#define TEST_QEMU_GUEST_DCFS_MOUNT_H_

// A dcfs mount in a guest test: daemon_mount.h's DaemonMount, started as
// mount.dcfs. `dcfs = True` of the `qemu_cc_test` puts the binary in the guest.

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "test/qemu/guest/daemon_mount.h"  // IWYU pragma: export

namespace dcfs {

// Where a dcfs mount is and how it is started: mount options are
// the dcfs mount options of the mount helper (docs/design.md, mount helper).
struct MountSpec {
  std::string source;      // the backing directory
  std::string mountpoint;  // an existing directory
  std::string cache_db;    // the cache database, in a directory that exists
  // e.g. "max_file_size=1G".
  std::vector<std::string> flags = {};
  // mount(8)'s generic flags, as given to the helper (e.g. "nosuid").
  std::vector<std::string> generic_flags = {};
  // Flags of the mount helper itself, before -o (e.g. "-N", "1").
  std::vector<std::string> helper_flags = {};
  // A command the daemon runs under (a tracer: strace ... --), empty for
  // none. Its last word is the program to run in place of kDcfsBinary, a
  // path whose last component is mount.dcfs, which the binary's argv[0]
  // dispatch reads; the mount helper's arguments follow it. The daemon's pid
  // is then the command's, and its exit status the command's.
  std::vector<std::string> run_under = {};
  // A directory the daemon runs chrooted at (with kDcfsBinary below it), or
  // empty for none. `source`, `mountpoint` and `cache_db` are then paths
  // under it, given to the daemon as seen from it.
  std::string root = {};
  // false: no foreground, so the wrapper forks the daemon (which logs to
  // syslog) and exits once it serves. Only under a `run_under` tracer that
  // follows forks (strace -f), whose pid lives as long as the daemon does.
  bool foreground = true;
  // The daemon's stdout and stderr are a socket whose other end the DaemonMount
  // keeps, unread, until CloseLog(): then its later log lines are writes to a
  // socket with no reader (EPIPE, and SIGPIPE), as when `dcfs | tee` loses
  // its tee. Log() then reads nothing.
  bool log_to_socket = false;
};

// Where guest/init puts the dcfs binary of a `qemu_cc_test` with `dcfs = True`
// (its data is under /test/data).
inline constexpr std::string_view kDcfsBinary = "/test/data/dcfs";

// Starts mount.dcfs (kDcfsBinary) as `spec` says; DaemonMount::Start().
absl::StatusOr<std::unique_ptr<DaemonMount> absl_nonnull> StartDcfsMount(
    MountSpec spec);

// Ends the daemon of `mount` with a SIGTERM and unmounts `mountpoint`, which it
// leaves mounted and dead, as a service manager and an administrator would. An
// error unless the daemon's exit status is 0. `mount` is done with.
absl::Status StopDcfsMount(DaemonMount &mount, std::string_view mountpoint);

// What a reboot does to /run, for a test that plays one with no dcfs mounted:
// the records that the disk of a cache failed go (dcfs/cache_failure.h), for
// which a start refuses the cache.
absl::Status ForgetCacheFailures();

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_DCFS_MOUNT_H_
