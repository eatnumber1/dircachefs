// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// Stand-ins for the kernel's calls that change what names hold, for proofs
// about programs that make them: each does to a NameTree what the kernel's call
// does to a file system, and answers as the kernel answers its caller, an errno
// as a negative number.
//
// harness_name_calls.cc proves, over the kernel's own code and its ramfs, that
// whatever the kernel answers and leaves is what the stand-in answers and
// leaves, or, where the kernel had no memory, what it does with a `refusal`.
// What these files may include: credential_calls.h.
//
// ramfs does not show all of it. A RENAME_WHITEOUT that is done, and the EEXIST
// of xfs (full_target_errno), rest on //test/qemu:kernel_facts_name_calls_test,
// which compares small cases with ext4, xfs and btrfs, and not on the proof.
//
// A NameTree has two names, each in a directory that the caller has open. The
// two directories may be one. Either may also be the object at the other name.
//
// What they assume of the call, and do not check:
// - its caller is root, on one mount that can be written, and each name is one
//   that may be made (not "." or "..", no slash, not too long);
// - no object is immutable, append-only or a mountpoint;
// - no other thread changes the names during the call.
// A directory further above or below the other name than the object at it is
// not something that a NameTree can say.

#ifndef DCFS_TOOLS_KERNEL_PROOF_NAME_CALLS_H_
#define DCFS_TOOLS_KERNEL_PROOF_NAME_CALLS_H_

#include <array>
#include <cstddef>
#include <cstdint>

namespace dcfs {

enum class NamedKind : uint32_t {
  // And what mknod makes besides: proved for a FIFO, and for no socket and no
  // device.
  kFile,
  kDirectory,
  kSymlink,
  kWhiteout,
};

struct NamedObject {
  NamedKind kind;
  // A directory has two, and one more for each directory in it. 0: removed. On
  // btrfs a directory that is not removed has one, whatever is in it: a proof
  // about a program may rest only on whether a directory's count is 0.
  uint32_t links;
  // How many names a directory has in it.
  uint32_t names;
};

// The places of a NameTree's objects. The proof of a program may use those
// between the first and the last as it likes.
inline constexpr size_t kNothing = 0;
inline constexpr size_t kMadeObject = 5;
inline constexpr size_t kNamedObjects = 6;
inline constexpr size_t kTreeNames = 2;

struct NameTree {
  // At kNothing none, and at kMadeObject what a call makes: free before it.
  std::array<NamedObject, kNamedObjects> objects;
  // Of each name, the place of the directory that it is in, and of the object
  // that it holds.
  std::array<size_t, kTreeNames> directory;
  std::array<size_t, kTreeNames> holds;
  // Whether the file system has RENAME_WHITEOUT.
  bool makes_whiteouts;
  // With which errno it refuses a rename that would replace a directory with
  // names in it: ENOTEMPTY, or on xfs EEXIST. (xfs refuses the removal of one
  // with ENOTEMPTY too.)
  int64_t full_target_errno;
};

// `refusal` is 0, or the answer (an errno as a negative number) with which the
// kernel refuses a call that it could have done, and changes nothing: it had no
// memory, or the file system no space or no more links for the object.
//
// renameat2 of the name `from` to the name `to`, which may be the same one.
int64_t KernelRenameAt(NameTree &tree, size_t from, size_t to, uint32_t flags,
                       int64_t refusal);
// linkat with AT_EMPTY_PATH of a descriptor on `object`, one that had a name
// (not made by O_TMPFILE), and may have it no more.
int64_t KernelLinkAt(NameTree &tree, size_t object, size_t to, int64_t refusal);
// mknodat, mkdirat or symlinkat, whichever makes a `kind`.
int64_t KernelMakeAt(NameTree &tree, size_t name, NamedKind kind,
                     int64_t refusal);
int64_t KernelUnlinkAt(NameTree &tree, size_t name, uint32_t flags,
                       int64_t refusal);

}  // namespace dcfs

#endif  // DCFS_TOOLS_KERNEL_PROOF_NAME_CALLS_H_
