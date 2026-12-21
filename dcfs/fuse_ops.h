// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_FUSE_OPS_H_
#define DCFS_FUSE_OPS_H_

#ifndef FUSE_USE_VERSION
#define FUSE_USE_VERSION FUSE_MAKE_VERSION(3, 18)
#endif

#include "fuse_lowlevel.h"

namespace dcfs {

// The fuse_lowlevel_ops table of the one request libfuse still serves,
// INIT (DirCacheFS::Init, for the DirCacheFS passed as the session's
// `userdata`); dcfs serves every other request itself (SessionLoop,
// FuseDispatch), and runs DirCacheFS::Destroy itself (SessionLoop's
// DESTROY and Finish; docs/plan/notes/own-fuse-protocol-2026-12-19.md,
// section 2.6).
fuse_lowlevel_ops MakeFuseOps();

}  // namespace dcfs

#endif  // DCFS_FUSE_OPS_H_
