// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What dcfs answers a FUSE_INIT: the flags it grants and the limits it
// names, for the reply @fusewire//fusewire:fuse_wire encodes and SessionLoop
// sends. It is the reply libfuse sent for dcfs
// (docs/plan/notes/own-fuse-protocol-2026-12-19.md, section 1.3):
// DirCacheFS's choices joined with libfuse 3.18.2's defaults (history: the
// bytes were once held to libfuse's, which has left the build).
#ifndef DCFS_FUSE_INIT_POLICY_H_
#define DCFS_FUSE_INIT_POLICY_H_

#include <cstdint>

#include "absl/status/statusor.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/init_choice.h"

namespace dcfs {

// Who answers a program's second read of a symlink.
enum class SymlinkRereads {
  kKernel,  // the kernel, with the target it kept (FUSE_CACHE_SYMLINKS)
  kDcfs,    // dcfs: a read may move the symlink's access time
};

// Who has a program's rights by POSIX ACLs checked.
enum class PosixAcls {
  kKernel,  // the kernel, by those that dcfs gives it (FUSE_POSIX_ACL)
  kNobody,  // the source's mount has none, and says so to who asks
};

// The reply to `offer`, for a backing whose stack depth dcfs declares as
// `max_backing_stack_depth`, on pages of `page_size` bytes.
// FailedPrecondition, naming it, when the offer lacks a flag dcfs requires
// (DONT_MASK, HANDLE_KILLPRIV_V2, and POSIX_ACL for PosixAcls::kKernel:
// DirCacheFS::Init says why).
absl::StatusOr<InitChoice> ChooseInit(const InitOffer &offer,
                                      uint32_t max_backing_stack_depth,
                                      uint32_t page_size,
                                      SymlinkRereads symlink_rereads,
                                      PosixAcls posix_acls);

}  // namespace dcfs

#endif  // DCFS_FUSE_INIT_POLICY_H_
