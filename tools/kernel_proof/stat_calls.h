// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// A stand-in for the kernel's statx, for proofs about programs that make it. It
// answers as the kernel answers its caller, an errno as a negative number.
//
// harness_stat_calls.cc proves over the kernel's own code that whatever the
// kernel answers and tells is what the stand-in answers and tells.
// What these files may include: credential_calls.h.
//
// What it assumes, and does not check:
// - the path or descriptor is a good one, and so is the address. An empty path
//   comes with AT_EMPTY_PATH;
// - the object and the caller are of the first user namespace, on a mount
//   without a mapping of ids, and the object has an owner and a group;
// - no security module is asked;
// - the file system tells all that it has, whatever the caller's mask. One with
//   multigrain timestamps leaves out times that nobody asks for.
// For a block device the kernel then puts the device's own block size and
// alignments there, which this does not.

#ifndef DCFS_TOOLS_KERNEL_PROOF_STAT_CALLS_H_
#define DCFS_TOOLS_KERNEL_PROOF_STAT_CALLS_H_

#include <linux/stat.h>

#include <cstdint>

namespace dcfs {

struct StatTime {
  int64_t seconds;
  uint32_t nanoseconds;
};

struct StatObject {
  uint32_t mode;
  uint32_t links;
  uint32_t owner;
  uint32_t group;
  uint64_t number;
  uint64_t size;
  uint64_t blocks;
  uint32_t block_size;
  StatTime atime;
  StatTime btime;
  StatTime ctime;
  StatTime mtime;
  // Of the file system, and of a device that the object is.
  uint32_t device_major;
  uint32_t device_minor;
  uint32_t rdev_major;
  uint32_t rdev_minor;
  // A quasi-directory that is mounted on when it is entered, and fs-verity.
  bool automount;
  bool verity;
  // Whether its file system has no access times.
  bool without_atime;
  // What the file system says that it tells besides STATX_BASIC_STATS, which
  // attributes the object has, and which the file system knows.
  uint32_t told;
  uint64_t attributes;
  uint64_t known_attributes;
  // Its mount: the number that is used again, and the other.
  uint32_t mount_number;
  uint64_t unique_mount_number;
  bool is_mount_root;
};

// `refusal` is what the file system refuses with, or 0. `to` is written only if
// the answer is 0.
int64_t KernelStatx(const StatObject &object, uint32_t flags, uint32_t mask,
                    struct statx &to, int64_t refusal);

}  // namespace dcfs

#endif  // DCFS_TOOLS_KERNEL_PROOF_STAT_CALLS_H_
