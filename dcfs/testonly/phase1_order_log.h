// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_PHASE1_ORDER_LOG_H_
#define DCFS_TESTONLY_PHASE1_ORDER_LOG_H_

#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/sqlite.h"

namespace dcfs {

// A record, in the connection's temp schema, of the order in which the cache
// writes the rows a mutation's phase 1 writes: an insert or an update of a
// row of the dirty, xattrs or inodes table, by triggers of the connection (no
// hook in dcfs). The order is what a test of "which inode
// first" reads, without any knob in the code under test.
inline absl::Status StartPhase1OrderLog(sqlite3::Connection &db) {
  RETURN_IF_ERROR(
      db.Exec("CREATE TEMP TABLE phase1_writes "
              "(n INTEGER PRIMARY KEY, inode INTEGER NOT NULL)"));
  // Each table and the column that names the inode in it.
  for (const auto &[table, column] :
       {std::pair<std::string_view, std::string_view>{"dirty", "inode"},
        {"xattrs", "inode"},
        {"inodes", "id"}}) {
    for (std::string_view event : {"INSERT", "UPDATE"}) {
      RETURN_IF_ERROR(db.Exec(
          absl::StrCat("CREATE TEMP TRIGGER phase1_", table, "_", event,
                       " AFTER ", event, " ON main.", table,
                       " BEGIN INSERT INTO phase1_writes (inode) VALUES (NEW.",
                       column, "); END")));
    }
  }
  return absl::OkStatus();
}

// Forgets what was logged so far.
inline absl::Status ClearPhase1OrderLog(sqlite3::Connection &db) {
  return db.Exec("DELETE FROM phase1_writes");
}

// The inodes of the logged writes, each once, in the order of its first one.
inline absl::StatusOr<std::vector<int64_t>> Phase1Order(
    sqlite3::Connection &db) {
  ASSIGN_OR_RETURN(sqlite3::Statement * rows,
                   db.Prepared("SELECT inode FROM phase1_writes "
                               "GROUP BY inode ORDER BY MIN(n)"));
  std::vector<int64_t> inodes;
  RETURN_IF_ERROR(rows->ForEachRow([&](sqlite3::Statement &row) {
    inodes.push_back(row.Column<int64_t>(0));
    return absl::OkStatus();
  }));
  return inodes;
}

}  // namespace dcfs

#endif  // DCFS_TESTONLY_PHASE1_ORDER_LOG_H_
