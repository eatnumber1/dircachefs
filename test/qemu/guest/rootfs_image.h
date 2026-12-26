// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_ROOTFS_IMAGE_H_
#define TEST_QEMU_GUEST_ROOTFS_IMAGE_H_

// The image that a guest test's `rootfs` attaches (qemu_cc_test.bzl), whose
// programs the test runs with chroot(8).

#include <string>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

// The image's device: run-qemu.sh --rootfs attaches it and names it as
// dcfs_rootfs= on the kernel command line.
absl::StatusOr<std::string> RootfsDevice();

// Mounts the image at `root`, a directory this makes, and what its programs
// expect in it: the guest's /proc, /sys and /dev, with what udev would do there
// (the links to /proc/self/fd, and nodes that every user may use), and a tmpfs
// on /tmp. Brings the loopback interface up, which guest/init does only for a
// guest script. All of it stays for the guest's life.
absl::Status MountRootfsImage(const std::string &root);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_ROOTFS_IMAGE_H_
