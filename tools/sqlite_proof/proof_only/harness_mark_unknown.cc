// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the stand-ins of //tools/parser_proof say of MarkAttrsUnknown
// (dcfs/metadata_cache.cc), over the real SQLite. If it says OK there is such a
// row, whose attributes are then not current; if it says NotFound there is
// none; any other error is of a call that failed. GetAttr says of each row else
// what it did, and without OK of that row too. Two runs, for one takes more
// than 27 GB: of every nodeid; and, with A_CALL_FAILS, of the file of
// cache_world.cc while any one system call of SQLite's fails with EIO.
#include <span>

#include "absl/status/status.h"
#include "bedrock/proof/crucible.h"
#include "dcfs/metadata_cache.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"
#include "tools/sqlite_proof/proof_only/os_ghost.h"

namespace dcfs {
namespace {

// Not covered: what harness_get_row.cc does not; what GetAttr does not read
// (the handle, the other columns, the names, the other tables); a call in an
// open transaction, where it is a savepoint of that one; and with a failed
// call, a nodeid without a row, and inodes 1 and 2.
void Prove() {
#ifdef A_CALL_FAILS
  // With inodes 1 and 2 too it takes 14 GB.
  std::span<const WorldRow> rows = std::span(kWorldRows).last<2>();
  InodeId id = rows.back().id;
  g_os.fail_at = CrucibleInt64("the call that fails");
  g_os.armed = true;
#else
  std::span<const WorldRow> rows = kWorldRows;
  InodeId id = CrucibleInt64("id");
#endif
  absl::Status marked = MarkAttrsUnknown(World(), id);
  g_os.armed = false;
  if (!marked.ok()) {
    if (marked.code() == absl::StatusCode::kNotFound) {
      Check(RowOf(id) == nullptr, "not-found-though-there");
    } else {
      Check(g_os.failed, "an-error-with-no-failure");
    }
    CheckRows(rows, /*unknown=*/0);
#ifdef VACUITY_REFUSE
    Check(false, "vacuity-refuse");
#endif
    return;
  }
  Check(RowOf(id) != nullptr, "marked-though-not-there");
  CheckRows(rows, id);
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
