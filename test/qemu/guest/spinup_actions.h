// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the user does in the spin-up ratchet's scenarios
// (guest/spinup_ratchet_test.cc over a disk's own filesystem,
// guest/spinup_ratchet_nfs_test.cc over NFS): the tree, its walk, the bursts
// of writes, the idle day. The same actions in both, so that a window of one
// is a window of the other.
#ifndef TEST_QEMU_GUEST_SPINUP_ACTIONS_H_
#define TEST_QEMU_GUEST_SPINUP_ACTIONS_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

// The populated tree: directories, files in each, files of the bursts.
inline constexpr int kBurstFiles = 24;
inline constexpr int kSmallBurstFiles = 8;
inline constexpr size_t kFileBytes = 4096;
// A burst treats its files in groups of four: one is chmodded, one renamed,
// one unlinked, one given an xattr.
inline constexpr size_t kGroup = 4;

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

// One pass over the kernel's shrinkers, through
// /sys/kernel/debug/shrinker/NAME-ID/{count,scan} (CONFIG_SHRINKER_DEBUG):
// each shrinker whose name does not start with `except_prefix` is told to
// scan as many objects as it counts. Returns what each counted, one number for
// each shrinker, memcg and node, in a fixed order.
absl::StatusOr<std::vector<uint64_t>> ScanShrinkersOnce(
    std::string_view except_prefix);

// Reads the count of the one shrinker whose name starts with `name_prefix`
// (/sys/kernel/debug/shrinker/NAME-ID/count) and returns the lines of it.
// Fails unless exactly one shrinker's name starts so. Reading a count calls
// the shrinker's count_objects, which nfsd's client shrinker uses to queue
// its delegation reaper (fs/nfsd/nfs4state.c:nfsd4_state_shrinker_count).
absl::StatusOr<std::string> ReadShrinkerCount(std::string_view name_prefix);

// Drops the page cache, then scans every shrinker but those named
// `except_prefix`* until a pass counts the same on each shrinker and node as
// the one before. A pass may spare what was referenced since the last one
// (fs/dcache.c:dentry_lru_isolate, fs/inode.c:inode_lru_isolate); the scan
// visits each object twice at most (mm/shrinker.c:do_shrink_slab), and a case
// of marked dentries was freed by one pass on 6.12 and 6.18. Fails unless
// exactly one shrinker's name starts with `only_one`, so that what is left
// alone is what was meant, and if the counts do not settle in `kMaxDropPasses`.
absl::Status DropAllBut(std::string_view except_prefix,
                        std::string_view only_one);

inline constexpr int kMaxDropPasses = 300;

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_SPINUP_ACTIONS_H_
