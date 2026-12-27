// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_DCFS_MOUNT_H_
#define TEST_QEMU_GUEST_DCFS_MOUNT_H_

// A dcfs mount in a guest test: guest.h's DaemonMount, started as mount.dcfs.
// `dcfs = True` of the `qemu_cc_test` puts the binary in the guest.

#include <memory>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "test/qemu/guest/guest.h"  // IWYU pragma: export

namespace dcfs {

// Starts mount.dcfs (kDcfsBinary) as `spec` says; DaemonMount::Start().
absl::StatusOr<std::unique_ptr<DaemonMount> absl_nonnull> StartDcfsMount(
    MountSpec spec);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_DCFS_MOUNT_H_
