// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_BTRFS_ROOT_ITEM_H_
#define TEST_QEMU_GUEST_BTRFS_ROOT_ITEM_H_

// Rewriting one root item of an unmounted btrfs on disk, for the kernel facts
// tests that need a root item no tool in the guest writes
// (kernel_facts_btrfs_subvol_test.cc: one with an all-zero uuid, as
// btrfs-convert before btrfs-progs v6.10 wrote it). Enough of the format for
// the guest's small single-device disks: one device, crc32c checksums
// (mkfs.btrfs's default), every copy of the leaf rewritten (DUP metadata).

#include <linux/btrfs_tree.h>

#include <cstdint>
#include <string_view>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"

namespace dcfs {

// Calls `edit` on the root item of tree `tree_id` (key tree_id, ROOT_ITEM)
// in the root tree of the unmounted btrfs on `device`, then writes the leaf
// back with its checksum to every copy, and fsyncs the device. The item
// must be full-size (a root item the kernel wrote since Linux 3.6); one
// short or missing, a checksum other than crc32c, or a chunk on another
// device is FAILED_PRECONDITION.
absl::Status EditRootItem(std::string_view device, uint64_t tree_id,
                          absl::FunctionRef<void(btrfs_root_item &)> edit);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_BTRFS_ROOT_ITEM_H_
