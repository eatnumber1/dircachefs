// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// Stand-ins for the kernel's calls that change an object's attributes
// (fchmodat2, fchownat, utimensat, truncate, ftruncate), for proofs about
// programs that make them. Each answers as the kernel answers its caller, an
// errno as a negative number.
//
// harness_attribute_calls.cc proves over the kernel's own code that whatever
// the kernel answers and leaves is what the stand-in answers and leaves. The
// file system is one that changes attributes by the kernel's common code
// (setattr_prepare, setattr_copy): Apply in attribute_calls.cc says what is
// taken of it. What these files may include: credential_calls.h.
//
// What they assume, and do not check:
// - the path or descriptor is a good one, and so are the addresses;
// - the object and the caller are of the first user namespace, on a mount
//   without a mapping of ids, and the object has an owner and a group;
// - utimensat names the object by a path, if only an empty one: with a null
// path
//   it refuses every flag;
// - the look for "security.capability" and its removal never fail, and nothing
//   says beforehand that there is none (S_NOSEC);
// - the object has no access ACL: a chmod(2) of one that has makes the file
//   system rewrite its mask (posix_acl_chmod);
// - no security module is asked, no lease on the file is to be broken, and no
//   signal ends the caller meanwhile;
// - the file system's timestamps are not multigrain ones, and it keeps times in
//   steps of 1 ns or 1 s.

#ifndef DCFS_TOOLS_KERNEL_PROOF_ATTRIBUTE_CALLS_H_
#define DCFS_TOOLS_KERNEL_PROOF_ATTRIBUTE_CALLS_H_

#include <array>
#include <cstdint>

namespace dcfs {

struct AttributeTime {
  int64_t seconds;
  int64_t nanoseconds;

  bool operator==(const AttributeTime &) const = default;
};

struct AttributeObject {
  // stat(2)'s
  uint32_t mode;
  uint32_t owner;
  uint32_t group;
  int64_t size;
  AttributeTime atime;
  AttributeTime mtime;
  AttributeTime ctime;
  // Whether it has a "security.capability" xattr.
  bool has_capability;
  // chattr(1)'s +i and +a, and fs-verity
  bool immutable;
  bool append_only;
  bool verity;
  // swapon(2), and a program that runs from it
  bool swap;
  bool executed;
  // What a write to its mount is refused with, or 0.
  int64_t mount_refusal;
  // The file system's limits: of a file's size, and of a time.
  int64_t largest;
  int64_t earliest;
  int64_t latest;
  // Whether it keeps only the seconds of a time; else the nanoseconds too.
  bool whole_seconds;
};

// Who calls, as the kernel sees them.
struct AttributeCaller {
  // credentials(7)'s file system ids, and one more group.
  uint32_t fsuid;
  uint32_t fsgid;
  uint32_t other_group;
  bool cap_chown;
  bool cap_fowner;
  bool cap_fsetid;
  // What the object's permission bits (or its file system) refuse to write
  // with, or 0.
  int64_t write_refusal;
  // RLIMIT_FSIZE
  uint64_t size_limit;
  // Set where the call sends a SIGXFSZ.
  bool size_signal;
};

struct AttributeFate {
  AttributeTime now;
  // What the file system refuses the change with, or 0.
  int64_t refusal;
  // Whether truncate(2) asks the mount before the permission bits, as it did
  // before 6.18.
  bool mount_first;
};

int64_t KernelFchmodat2(AttributeObject &object, const AttributeCaller &caller,
                        uint32_t mode, uint32_t flags,
                        const AttributeFate &fate);
// An `owner` or `group` of -1 stays as it is.
int64_t KernelFchownat(AttributeObject &object, const AttributeCaller &caller,
                       uint32_t owner, uint32_t group, uint32_t flags,
                       const AttributeFate &fate);
// The access time and the modification time; null is now for both.
int64_t KernelUtimensat(AttributeObject &object, const AttributeCaller &caller,
                        const std::array<AttributeTime, 2> *_Nullable times,
                        uint32_t flags, const AttributeFate &fate);
int64_t KernelTruncate(AttributeObject &object, AttributeCaller &caller,
                       int64_t size, const AttributeFate &fate);
// `writable`: the descriptor was opened to write.
int64_t KernelFtruncate(AttributeObject &object, AttributeCaller &caller,
                        bool writable, int64_t size, const AttributeFate &fate);

}  // namespace dcfs

#endif  // DCFS_TOOLS_KERNEL_PROOF_ATTRIBUTE_CALLS_H_
