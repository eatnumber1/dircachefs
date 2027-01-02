// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What MarkHiddenNameFound (dcfs/metadata_cache.cc) does over the real SQLite,
// while any one system call fails with EIO, or none. Once it says OK, the
// attributes of the file are not known, it and the directory are dirty, which a
// sync point is due for, and a fill that read the file before may not record
// its links: neither then nor as the rows are committed. One that read the
// directory may. Without OK the rows are as they were.
#include <array>
#include <cstddef>
#include <cstdint>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/proof/crucible.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "sqlite3.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"
#include "tools/sqlite_proof/proof_only/os_ghost.h"

namespace dcfs {
namespace {

constexpr WorldRow kFile = kWorldRows.back();
constexpr WorldRow kDirectory =
    kWorldRows[static_cast<size_t>(kFile.parent) - 1];
constexpr std::array kBoth = {kDirectory, kFile};
// Our choice: room in guards_only for more than the one file.
constexpr size_t kRoom = 8;

int AtCommit(void *absl_nonnull fill) {
  Check(!CanFill(World(), *static_cast<const CacheFill *>(fill), kFile.id),
        "its-links-at-the-commit");
  return 0;
}

bool DirtyIs(Context &ctx, InodeId id, bool dirty) {
  absl::StatusOr<bool> found = IsDirty(ctx, id);
  return found.ok() && *found == dirty;
}

// Checks what the database says, in World() and in another connection, which
// reads the files.
void CheckRowsAre(bool after) {
  Check(Says(World(), kFile, after) && Says(Reader(), kFile, after), "its-row");
  Check(Says(World(), kDirectory, /*marked=*/false) &&
            Says(Reader(), kDirectory, /*marked=*/false),
        "the-directory's-row");
  for (const WorldRow &row : kBoth) {
    Check(DirtyIs(World(), row.id, after) && DirtyIs(Reader(), row.id, after),
          "the-dirty-rows");
  }
}

// Not covered: what harness_get_row.cc does not; a number that no row has, or
// several have; rows that are dirty before; and an open transaction.
void Prove() {
  AssertMayWaitForDisk();
  Context &ctx = World();
  CacheFill before = BeginFill(ctx);
  // (Nothing else is dirty that a sync point could clear.)
  ctx.dirty.any = false;
  sqlite3_commit_hook(ctx.db.Get(), AtCommit, &before);
  g_os.fail_at = CrucibleInt64("the call that fails");
  // (With a number past the last call none fails.)
  CrucibleAssume(static_cast<uint8_t>(g_os.fail_at >= 0), "a call or none", 0);
  g_os.armed = true;
  absl::Status marked =
      MarkHiddenNameFound(ctx, kDirectory.id, kFile.backing_ino);
  g_os.armed = false;
  sqlite3_commit_hook(ctx.db.Get(), nullptr, nullptr);
  Check(!ctx.db.InTransaction(), "left-open");
  Check(ctx.fills.inflight.empty(), "left-in-flight");
  if (!marked.ok()) {
    Check(g_os.failed && !absl::IsNotFound(marked), "an-error-with-no-failure");
    CheckRowsAre(/*after=*/false);
#ifdef VACUITY_REFUSE
    Check(false, "vacuity-refuse");
#endif
    return;
  }
  Check(!CanFill(ctx, before, kFile.id), "its-links-from-before");
  Check(CanFill(ctx, before, kDirectory.id), "no-fill-of-the-directory");
  CheckRowsAre(/*after=*/true);
  Check(ctx.dirty.any, "no-sync-point-is-due");
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
}

}  // namespace

// Room for the file, as the setup makes in the other maps of the guards: crux
// cannot follow a table's allocation.
void EndOfSetup() { World().fills.guards_only.reserve(kRoom); }

}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
