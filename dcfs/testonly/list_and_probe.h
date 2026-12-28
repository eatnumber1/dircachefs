// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_LIST_AND_PROBE_H_
#define DCFS_TESTONLY_LIST_AND_PROBE_H_

#include "absl/status/status.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"

namespace dcfs {

// Has the cache know every name in `dir` and its object, as a program's
// `ls -l` of it does, with no request.
absl::Status ListAndProbe(Context &ctx, InodeId dir);

}  // namespace dcfs

#endif  // DCFS_TESTONLY_LIST_AND_PROBE_H_
