// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the stand-ins of //tools/parser_proof say of InvalidateInode
// (dcfs/metadata_cache.cc), over the real SQLite. If it says OK there was such
// a row, which is gone, and the name that led to it and the names in it are
// unknown; if it says NotFound there was none; any other error is of a call
// that failed, or of the root, which cannot be invalidated. Every other row and
// name is as it was, and without OK all are. Two runs: of every nodeid; and,
// with A_CALL_FAILS, of the file of cache_world.cc, while any one system call
// of SQLite's fails with EIO. With DELETE_INODE, the latter of DeleteInode and
// a held inode: its hold goes too, and then alone who asked is told.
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

#ifdef DELETE_INODE
// The one that is held.
constexpr std::span<const WorldRow> kRows =
    std::span(kWorldRows).subspan<kHeld - 1, 1>();
#elif defined(A_CALL_FAILS)
constexpr std::span<const WorldRow> kRows = std::span(kWorldRows).last<1>();
#else
constexpr std::span<const WorldRow> kRows = kWorldRows;
#endif

#ifdef DELETE_INODE
// One run of all the calls that may fail takes 27 GB: so one is of those before
// this one, and one of the others, and of no failure.
constexpr int kFirstLateCall = 11;
#ifdef EARLY_CALLS
constexpr bool kEarly = true;
#else
constexpr bool kEarly = false;
#endif

int g_told = 0;

absl::Status Run(InodeId id) {
  return DeleteInode(World(), id, [] {
    ++g_told;
    Check(!World().db.InTransaction(), "told-before-the-end");
  });
}

// Checks that who asked was told if the inode is `gone`, and that its hold is
// there if not.
void CheckHold(bool gone) {
  Check(g_told == (gone ? 1 : 0), "told");
  absl::StatusOr<bool> here = IsHeld(World(), kHeld);
  absl::StatusOr<bool> there = IsHeld(Reader(), kHeld);
  Check(here.ok() && there.ok() && *here != gone && *there != gone, "its-hold");
}
#else
absl::Status Run(InodeId id) { return InvalidateInode(World(), id); }
void CheckHold(bool) {}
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
#ifdef DELETE_INODE
  CrucibleAssume((g_os.fail_at < kFirstLateCall) == kEarly ? 1 : 0,
                 "one of the calls of this run", 0);
#endif
  g_os.armed = true;
#else
  InodeId id = CrucibleInt64("id");
#endif
  absl::Status gone = Run(id);
  g_os.armed = false;
  if (!gone.ok()) {
    if (absl::IsNotFound(gone)) {
      Check(RowOf(id) == nullptr, "not-found-though-there");
    } else {
      Check(g_os.failed || id == kRootInode, "an-error-with-no-failure");
    }
    CheckAll(/*gone=*/0);
    CheckHold(/*gone=*/false);
#ifdef VACUITY_REFUSE
    Check(false, "vacuity-refuse");
#endif
    return;
  }
  Check(RowOf(id) != nullptr && id != kRootInode, "gone-though-not-there");
  CheckAll(id);
  CheckHold(/*gone=*/true);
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
