// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the stand-ins of //tools/parser_proof say of InvalidateInode
// (dcfs/metadata_cache.cc), over the real SQLite. If it says OK there was such
// a row, which is gone, and the name that led to it and the names in it are
// unknown; if it says NotFound there was none; any other error is of a call
// that failed, or of the root, which cannot be invalidated. Every other row and
// name is as it was, and without OK all are. Two runs: of every nodeid; and,
// with A_CALL_FAILS, of the file of cache_world.cc, while any one system call
// of SQLite's fails with EIO.
#include <span>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/proof/crucible.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"
#include "tools/sqlite_proof/proof_only/os_ghost.h"

namespace dcfs {
namespace {

bool LeadsTo(InodeId parent, std::string_view name, InodeId id) {
  for (Context *ctx : {&World(), &Reader()}) {
    absl::StatusOr<LookupResult> known = CachedLookup(*ctx, parent, name);
    if (!known.ok() || known->kind != LookupResult::Kind::kFound ||
        known->id != id) {
      return false;
    }
  }
  return true;
}

bool IsUnknown(InodeId parent, std::string_view name) {
  for (Context *ctx : {&World(), &Reader()}) {
    absl::StatusOr<LookupResult> known = CachedLookup(*ctx, parent, name);
    if (!known.ok() || known->kind != LookupResult::Kind::kUnknown) {
      return false;
    }
  }
  return true;
}

#ifdef A_CALL_FAILS
constexpr std::span<const WorldRow> kRows = std::span(kWorldRows).last<1>();
#else
constexpr std::span<const WorldRow> kRows = kWorldRows;
#endif

// Checks the rows of kRows and their names: `gone` has none, or is 0.
void CheckAll(InodeId gone) {
  for (const WorldRow &row : kRows) {
    if (row.id == gone) {
      Check(HasNoRow(World(), row.id) && HasNoRow(Reader(), row.id), "its-row");
    } else {
      Check(Says(World(), row, /*marked=*/false) &&
                Says(Reader(), row, /*marked=*/false),
            "another-row");
    }
    if (row.parent == 0) continue;
    if (row.id == gone || row.parent == gone) {
      Check(IsUnknown(row.parent, row.name), "its-names");
    } else {
      Check(LeadsTo(row.parent, row.name, row.id), "another-name");
    }
  }
#ifndef A_CALL_FAILS
  CheckLookup(kAbsent, LookupResult::Kind::kNegative, "an-absent-name");
#endif
}

// Not covered: what harness_get_row.cc does not; the xattrs, the link target
// and what else is kept of an inode; a call in an open transaction; and with a
// failed call, any other row or name than those of that file.
void Prove() {
#ifdef A_CALL_FAILS
  InodeId id = kRows.back().id;
  g_os.fail_at = CrucibleInt64("the call that fails");
  g_os.armed = true;
#else
  InodeId id = CrucibleInt64("id");
#endif
  absl::Status gone = InvalidateInode(World(), id);
  g_os.armed = false;
  if (!gone.ok()) {
    if (absl::IsNotFound(gone)) {
      Check(RowOf(id) == nullptr, "not-found-though-there");
    } else {
      Check(g_os.failed || id == kRootInode, "an-error-with-no-failure");
    }
    CheckAll(/*gone=*/0);
#ifdef VACUITY_REFUSE
    Check(false, "vacuity-refuse");
#endif
    return;
  }
  Check(RowOf(id) != nullptr && id != kRootInode, "gone-though-not-there");
  CheckAll(id);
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
