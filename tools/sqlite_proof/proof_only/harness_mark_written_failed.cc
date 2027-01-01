// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the stand-in of //tools/parser_proof says of MarkWrittenFailed
// (dcfs/metadata_cache.cc), after a sync of the whole file system that failed,
// over the real SQLite, while any one system call fails with EIO, or none.
// Every file that is held for writing then has a dirty row that no sync clears,
// whether it had one (inode 2) or not (inode 4), and so has one that is no
// longer held but has the row of a written file (inode 3); the root's is as it
// was. If not, all rows are as they were, and it is remembered that they have
// to be marked. It may say that it failed though they are.
#include <cstdint>

#include "absl/status/status.h"
#include "bedrock/proof/crucible.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"
#include "tools/sqlite_proof/proof_only/os_ghost.h"

namespace dcfs {
namespace {

constexpr InodeId kClean = 4;
// Written to, and no longer held.
constexpr InodeId kLetGo = 3;

constexpr DirtySays kChangedRow = {
    .needs = static_cast<int64_t>(DirtyNeeds::kChanged)};
constexpr DirtySays kWrittenRow = {
    .needs = static_cast<int64_t>(DirtyNeeds::kWritten)};
constexpr DirtySays kFailedRow = {
    .needs = static_cast<int64_t>(DirtyNeeds::kFailed)};

bool RowsAre(Context &ctx, bool marked) {
  return DirtyRowIs(ctx, kRootInode, &kChangedRow) &&
         DirtyRowIs(ctx, kHeld, marked ? &kFailedRow : &kChangedRow) &&
         DirtyRowIs(ctx, kLetGo, marked ? &kFailedRow : &kWrittenRow) &&
         DirtyRowIs(ctx, kClean, marked ? &kFailedRow : nullptr);
}

// Not covered: what harness_get_row.cc does not; the reason and the number of a
// row; and the one failure that os_ghost.h names (mark_kept_locked).
void Prove() {
  Context &ctx = World();
  // As after a sync point, so that what sets it is seen.
  ctx.dirty.any = false;
  g_os.fail_at = CrucibleInt64("the call that fails");
  g_os.armed = true;
  absl::Status done = MarkWrittenFailed(ctx);
  g_os.armed = false;
  // The count after the commit is a read, which moves a read mark.
  CrucibleAssume(static_cast<uint8_t>(!g_os.mark_kept_locked),
                 "not that a read mark stays locked", 0);
  bool marked = !ctx.dirty.unrecorded_failed_syncfs;
  Check(RowsAre(World(), marked) && RowsAre(Reader(), marked), "the-rows");
  if (!done.ok()) {
    Check(g_os.failed && !absl::IsNotFound(done), "an-error-with-no-failure");
#ifdef VACUITY_REFUSE
    Check(false, "vacuity-refuse");
#endif
    return;
  }
  Check(marked, "ok-though-not-marked");
  // The root's row waits for one.
  Check(ctx.dirty.any, "no-sync-point-is-due");
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
}

}  // namespace

void EndOfSetup() {
  Check(MarkWrittenHeld(World(), kClean).ok(), "setup: a hold");
  Check(MarkUnseenStore(World(), kLetGo).ok(), "setup: a written file");
}

}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
