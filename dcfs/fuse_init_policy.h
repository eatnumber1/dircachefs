// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What dcfs answers a FUSE_INIT: the flags it grants and the limits it
// names, for the reply //dcfs:fuse_wire encodes. It is the reply dcfs sends
// through libfuse today (docs/plan/notes/own-fuse-protocol-2026-12-19.md,
// section 1.3): DirCacheFS::Init's choices (libfuse_capabilities.h) joined
// with libfuse 3.18.2's defaults. Until dcfs answers INIT itself, the
// golden tests hold the two to the same bytes
// (dcfs/testonly/fuse_wire_cases.h).
#ifndef DCFS_FUSE_INIT_POLICY_H_
#define DCFS_FUSE_INIT_POLICY_H_

#include <cstdint>

#include "absl/status/statusor.h"
#include "dcfs/fuse_wire.h"

namespace dcfs {

struct InitChoice {
  InitGrants grants;
  InitLimits limits;
};

// The reply to `offer`, for a backing whose stack depth dcfs declares as
// `max_backing_stack_depth`, on pages of `page_size` bytes.
// FailedPrecondition, naming it, when the offer lacks a flag dcfs requires
// (POSIX_ACL, DONT_MASK, HANDLE_KILLPRIV_V2: DirCacheFS::Init says why).
absl::StatusOr<InitChoice> ChooseInit(const InitOffer &offer,
                                      uint32_t max_backing_stack_depth,
                                      uint32_t page_size);

}  // namespace dcfs

#endif  // DCFS_FUSE_INIT_POLICY_H_
