// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the user does in the spin-up ratchet's scenarios
// (guest/spinup_ratchet_test.cc over a disk's own filesystem,
// guest/spinup_ratchet_nfs_test.cc over NFS): the tree, its walk, the bursts
// of writes, the idle day. The same actions in both, so that a window of one
// is a window of the other.
#ifndef TEST_QEMU_GUEST_SPINUP_ACTIONS_H_
#define TEST_QEMU_GUEST_SPINUP_ACTIONS_H_

#include <cstddef>
#include <string_view>

#include "absl/status/status.h"

namespace dcfs {

// The populated tree: directories, files in each, files of the bursts.
inline constexpr int kBurstFiles = 24;
inline constexpr int kSmallBurstFiles = 8;
inline constexpr size_t kFileBytes = 4096;

// A user's `ls -lR` of `root`: readdir, lstat and listxattr of every entry,
// readlink of a symlink. No file's data is read.
absl::Status Walk(std::string_view root);

// The user's writes through the mount `mnt`: create and fill `files` files
// (named `prefix` and a number), chmod some, rename some, unlink some, set an
// xattr on some.
absl::Status Burst(std::string_view mnt, std::string_view prefix, int files);

// The backing tree dcfs is started over, made in `backing`.
absl::Status Populate(std::string_view backing);

// A day and an hour on, by the real-time clock: set, never waited for.
absl::Status StepClock();

// A line that says how far the guest's clocks have gone.
absl::Status SayClocks(std::string_view when);

// Drops the kernel's caches: the page cache and buffers (drop_caches 1), and
// with `whole` the inodes and dentries too (3).
absl::Status DropCaches(bool whole);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_SPINUP_ACTIONS_H_
