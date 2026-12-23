// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/cache_rows.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/sqlite.h"

namespace dcfs {

absl::StatusOr<std::vector<InodeId>> ListDirty(Context &ctx) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                   ctx.db.Prepared("SELECT inode FROM dirty ORDER BY inode"));
  std::vector<InodeId> ids;
  RETURN_IF_ERROR(stmt->ForEachRow([&](sqlite3::Statement &row) {
    ids.push_back(row.Column<int64_t>(0));
    return absl::OkStatus();
  }));
  return ids;
}

absl::Status ExecOnCache(const std::string &path, std::string_view sql) {
  ASSIGN_OR_RETURN(sqlite3::Connection db,
                   sqlite3::ConnectionFactory{.path = path}.Open());
  RETURN_IF_ERROR(db.Exec(sql));
  return db.Close();
}

}  // namespace dcfs
