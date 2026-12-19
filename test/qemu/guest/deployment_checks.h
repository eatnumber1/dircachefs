// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the deployment tests (guest/deployment_test.cc and
// guest/snapraid_layout_test.cc) share: btrfs subvolumes made, deleted and
// found by tree id, the subvolume roots a daemon holds, and the check of a
// daemon's log for a change it took to be made behind its back.
#ifndef TEST_QEMU_GUEST_DEPLOYMENT_CHECKS_H_
#define TEST_QEMU_GUEST_DEPLOYMENT_CHECKS_H_

#include <sys/types.h>

#include <cstdint>
#include <string_view>

#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

// Copies `name` into an ioctl's fixed name field, keeping its last byte the
// NUL that ends it (the names here are a few bytes long).
template <typename Args>
void SetName(Args &args, std::string_view name) {
  name.copy(args.name, sizeof(args.name) - 1);
}

// An empty subvolume `name` in the directory `dir`
// (fs/btrfs/ioctl.c:btrfs_ioctl_snap_create, create_subvol).
absl::Status MakeSubvolume(std::string_view dir, std::string_view name);

// Deletes the subvolume `name` in the directory `dir`
// (fs/btrfs/ioctl.c:btrfs_ioctl_snap_destroy).
absl::Status DeleteSubvolume(std::string_view dir, std::string_view name);

// The tree id of the subvolume whose root `path` is
// (fs/btrfs/ioctl.c:btrfs_ioctl_get_subvol_info).
absl::StatusOr<uint64_t> TreeIdOf(std::string_view path);

// What daemon `pid` holds descriptors on, as dcfs's pins of stubs: the
// subvolume roots among them (inode 256: kernel_facts_btrfs_subvol_test:
// ASubvolumeRootIsInode256OnADeviceOfItsOwn), each by its /proc/PID/fd
// link, which opens the object the descriptor is on, a deleted one too. A
// descriptor dcfs closes during the walk is skipped (ENOENT).
struct HeldRoots {
  absl::flat_hash_set<uint64_t> tree_ids;  // of the live subvolumes
  int deleted = 0;  // roots of deleted subvolumes (link "... (deleted)")
};

absl::StatusOr<HeldRoots> HeldRootsOf(pid_t pid);

// How many times `what` occurs in `text`, the occurrences not overlapping.
int64_t Occurrences(std::string_view text, std::string_view what);

// What dcfs logs when it finds a backing object changed behind its back.
inline constexpr std::string_view kOutOfBand = "out-of-band change";

// The log of a daemon that met nothing it takes for a change behind its back:
// a gtest failure for each error line and for each "out-of-band change".
void ExpectNoOutOfBandChange(std::string_view log);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_DEPLOYMENT_CHECKS_H_
