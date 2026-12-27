// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_DCFS_MOUNT_H_
#define TEST_QEMU_GUEST_DCFS_MOUNT_H_

// A dcfs mount in a guest test: guest.h's DaemonMount, started as mount.dcfs.
// `dcfs = True` of the `qemu_cc_test` puts the binary in the guest.

#include <memory>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "test/qemu/guest/guest.h"  // IWYU pragma: export

namespace dcfs {

// Starts mount.dcfs (kDcfsBinary) as `spec` says; DaemonMount::Start().
absl::StatusOr<std::unique_ptr<DaemonMount> absl_nonnull> StartDcfsMount(
    MountSpec spec);

// Ends the daemon of `mount` with a SIGTERM and unmounts `mountpoint`, which it
// leaves mounted and dead, as a service manager and an administrator would. An
// error unless the daemon's exit status is 0. `mount` is done with.
absl::Status StopDcfsMount(DaemonMount &mount, std::string_view mountpoint);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_DCFS_MOUNT_H_
