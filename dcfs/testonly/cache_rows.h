// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_CACHE_ROWS_H_
#define DCFS_TESTONLY_CACHE_ROWS_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"

namespace dcfs {

// The inodes in the cache's dirty table, sorted: a mutation's rows and the
// atime-only ones alike.
absl::StatusOr<std::vector<InodeId>> ListDirty(Context &ctx);

// Runs `sql` on the cache database at `path`, which no daemon has open.
absl::Status ExecOnCache(const std::string &path, std::string_view sql);

// The number that `sql`, a query of one row and column, selects from the cache
// database at `path`. A daemon may have it open, but must be held or idle: the
// database and its log are copied one after the other. A statement that writes
// is an error, and writes nothing.
absl::StatusOr<int64_t> CountInCache(const std::string &path,
                                     std::string_view sql);

}  // namespace dcfs

#endif  // DCFS_TESTONLY_CACHE_ROWS_H_
