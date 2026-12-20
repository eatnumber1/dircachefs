// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_CACHE_VS_BACKING_H_
#define DCFS_TESTONLY_CACHE_VS_BACKING_H_

#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "dcfs/context.h"

namespace dcfs {

// Every record the cache database `ctx.db` holds as current that the backing
// filesystem contradicts (formal/dcfs.tla's CacheNeverWrong, against the real
// backing), one line each; empty when they agree. For a recovery's check
// when nothing changes the backing behind dcfs (CrashSitesTest). Reads the
// backing through each row's handle, never a path (`ctx.mounts` holds the
// source's mount fd, as Startup leaves it). The checks are listed in
// cache_vs_backing.cc.
absl::StatusOr<std::vector<std::string>> CacheDisagreements(Context &ctx);

}  // namespace dcfs

#endif  // DCFS_TESTONLY_CACHE_VS_BACKING_H_
