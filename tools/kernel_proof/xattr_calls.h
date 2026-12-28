// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// Stand-ins for the kernel's calls on extended attributes (getxattr, setxattr,
// removexattr, listxattr and their f* and l* forms), for proofs about programs
// that make them. Each answers as the kernel answers its caller, an errno as a
// negative number.
//
// harness_xattr_calls.cc proves over the kernel's own code that whatever the
// kernel answers and leaves is what the stand-in answers and leaves. What the
// file system does with an xattr once the kernel asks it is not the kernel's
// common code: Read and Write in xattr_calls.cc say what is taken of it.
// What these files may include: credential_calls.h.
//
// What they assume, and do not check:
// - the path or descriptor is a good one, and so are the addresses;
// - the name is none of those that the kernel treats in a way of its own:
//   "security.capability" and the POSIX ACLs ("system.posix_acl_*");
// - no security module is asked, and no lease on the file is to be broken;
// - the mount and the file system map the object's owner and group (else every
//   change is EPERM), and its inode is not a bad one (else EIO);
// - the file system is of the first user namespace. One of another asks for the
//   CAP_SYS_ADMIN of its own for "security.", and of the first for "trusted.";
// - it has handlers for the prefixes "user.", "trusted.", "security." and
//   "system." and no others: none for a whole name, as NFS has for
//   "system.nfs4_acl" (so that "system." alone is no EINVAL there), and none
//   for every name, as FUSE and overlayfs have;
// - it has a listxattr of its own, if it has xattrs.

#ifndef DCFS_TOOLS_KERNEL_PROOF_XATTR_CALLS_H_
#define DCFS_TOOLS_KERNEL_PROOF_XATTR_CALLS_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace dcfs {

// Of a value's bytes only the first ones are kept: the others go where they go.
inline constexpr size_t kXattrBytes = 2;

// A value, or a list of names. A byte that `length` does not reach is any.
struct XattrBytes {
  size_t length;
  std::array<char, kXattrBytes> first;
};

struct XattrObject {
  // stat(2)'s st_mode
  uint32_t mode;
  // chattr(1)'s +i or +a
  bool unchangeable;
  // What a write to its mount is refused with, or 0.
  int64_t mount_refusal;
  // Whether its file system has xattrs, and with this prefix.
  bool has_xattrs;
  bool has_prefix;
  // Whether a socket may have "user." ones (since 7.0).
  bool sockets_have_users;
  // The one xattr that a call names.
  bool there;
  XattrBytes value;
  // All names, each with a NUL after it.
  XattrBytes names;
};

// Who calls, as the kernel sees them.
struct XattrCaller {
  // CAP_SYS_ADMIN
  bool admin;
  // The object's owner, or CAP_FOWNER.
  bool owner;
  // What the object's permission bits (or its file system) refuse to read and
  // to write with, or 0.
  int64_t read_refusal;
  int64_t write_refusal;
};

// What goes wrong if it is asked for.
struct XattrFate {
  bool no_memory;
  // What the file system refuses the xattr with, or 0.
  int64_t refusal;
};

// `size` is what `value` has room for; 0 asks for the length alone. `value` is
// written only if the answer is more than 0, and `size` is not 0.
int64_t KernelGetxattr(const XattrObject &object, const XattrCaller &caller,
                       std::string_view name, size_t size, XattrBytes &value,
                       const XattrFate &fate);
int64_t KernelSetxattr(XattrObject &object, const XattrCaller &caller,
                       std::string_view name, const XattrBytes &value,
                       uint32_t flags, const XattrFate &fate);
int64_t KernelRemovexattr(XattrObject &object, const XattrCaller &caller,
                          std::string_view name, const XattrFate &fate);
int64_t KernelListxattr(const XattrObject &object, size_t size,
                        XattrBytes &names, const XattrFate &fate);

}  // namespace dcfs

#endif  // DCFS_TOOLS_KERNEL_PROOF_XATTR_CALLS_H_
