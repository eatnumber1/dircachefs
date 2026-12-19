// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The capabilities DirCacheFS asks of libfuse's INIT, on its fuse_conn_info:
// the part of DirCacheFS::Init that needs no filesystem, so that the golden
// tests can run it on libfuse's own INIT (dcfs/testonly/fuse_wire_libfuse.cc)
// and hold //dcfs:fuse_init_policy to it. It goes when dcfs answers INIT
// itself (docs/plan/notes/own-fuse-protocol-2026-12-19.md, slice e).
#ifndef DCFS_LIBFUSE_CAPABILITIES_H_
#define DCFS_LIBFUSE_CAPABILITIES_H_

#define FUSE_USE_VERSION FUSE_MAKE_VERSION(3, 18)

#include <cstdint>

#include "absl/status/statusor.h"
#include "fuse_lowlevel.h"

namespace dcfs {

// Sets and unsets on `conn` the capabilities dcfs wants, and declares the
// backing's stack depth as `max_backing_stack_depth`. Returns whether
// passthrough was requested (the kernel offered it), or FailedPrecondition,
// naming it, when the kernel does not offer a capability dcfs requires.
absl::StatusOr<bool> RequestCapabilities(struct fuse_conn_info &conn,
                                         uint32_t max_backing_stack_depth);

}  // namespace dcfs

#endif  // DCFS_LIBFUSE_CAPABILITIES_H_
