// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// A stand-in for the kernel's openat(2) of an object that is there, for proofs
// about programs that call it. It answers as the kernel answers its caller, an
// errno as a negative number. What O_CREAT does to names is name_calls.h's.
//
// harness_open_calls.cc proves over the kernel's own code that whatever the
// kernel answers and leaves is what the stand-in answers and leaves. What these
// files may include: credential_calls.h.
//
// What it assumes, and does not check:
// - the path is a good one that ends at the object, the caller may search each
//   directory on the way, and the object is a symlink only with O_NOFOLLOW;
// - the flags have no O_CREAT, no O_TMPFILE and no O_EMPTYPATH;
// - the object and the caller are of the first user namespace, on a mount
//   without a mapping of ids, and the object has an owner and a group;
// - the file system checks rights by the kernel's common code
//   (generic_permission), and the object has no ACL;
// - its inode is not a bad one, and the file system or the driver that opens it
//   leaves the modes of the file as they are;
// - no security module and no fanotify(7) listener is asked, and no lease on
//   the file is to be broken;
// - the kernel has memory, and the machine has files left.

#ifndef DCFS_TOOLS_KERNEL_PROOF_OPEN_CALLS_H_
#define DCFS_TOOLS_KERNEL_PROOF_OPEN_CALLS_H_

#include <cstdint>

namespace dcfs {

struct OpenObject {
  // stat(2)'s
  uint32_t mode;
  uint32_t owner;
  uint32_t group;
  // chattr(1)'s +i and +a
  bool immutable;
  bool append_only;
  // The open files that may write to it. Below 0 it is what runs programs, or
  // swap, and nobody may.
  int32_t writers;
  // Whether its file system can be read only.
  bool read_only;
  // What a write to its mount is refused with, or 0.
  int64_t mount_refusal;
  // Whether its mount has "nodev".
  bool no_devices;
};

// Who calls, as the kernel sees them.
struct OpenCaller {
  // credentials(7)'s file system ids, and one more group.
  uint32_t fsuid;
  uint32_t fsgid;
  uint32_t other_group;
  bool cap_dac_override;
  bool cap_dac_read_search;
  bool cap_fowner;
  // The lowest descriptor that is free, or -EMFILE.
  int64_t descriptor;
};

struct OpenFate {
  // What the file system, or what a device, a pipe or a socket has in its
  // place, refuses the open with, or 0: ENXIO for each socket, EINTR where a
  // signal ends the wait for a pipe's other end.
  int64_t refusal;
  // Whether it can read and write without the page cache (O_DIRECT).
  bool direct;
  // What the truncation of O_TRUNC is refused with, or 0.
  int64_t truncate_refusal;
};

// What the descriptor stands for, where the answer is one.
struct OpenedFile {
  // fcntl(2)'s F_GETFL and F_GETFD
  uint32_t status;
  bool close_on_exec;
  // Whether read(2) and write(2) are allowed.
  bool reads;
  bool writes;
};

// `truncated`: whether the kernel had the file system cut the object to 0 bytes
// (its times and set-id bits are not told).
int64_t KernelOpenat(OpenObject &object, const OpenCaller &caller,
                     uint32_t flags, const OpenFate &fate, OpenedFile &file,
                     bool &truncated);

}  // namespace dcfs

#endif  // DCFS_TOOLS_KERNEL_PROOF_OPEN_CALLS_H_
