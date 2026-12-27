// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the stand-ins of //tools/parser_proof say of the end of an object's
// fsync (dcfs/metadata_cache.cc), over the real SQLite, while any one system
// call fails with EIO, or none. MARK_FAILED: MarkSyncFailed says OK of a dirty
// row that no sync clears, with the errno, or it is remembered. MARK_STORE:
// after MarkUnseenStore the row waits for the file's fsync, but one of a
// failure is as it was. If neither, ClearSynced: the row is gone, but one of a
// failure stays (FAILED_BEFORE), and one that changed since (CHANGED_SINCE), of
// which it says so. Without OK the row is as it was. DIRTY_BEFORE: there is a
// dirty row.
#include <cerrno>
#include <cstdint>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/proof/crucible.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"
#include "tools/sqlite_proof/proof_only/os_ghost.h"

namespace dcfs {
namespace {

// Another than the failing call's.
constexpr int kErrno = ENOSPC;

constexpr DirtySays kFailedRow = {
    .needs = static_cast<int64_t>(DirtyNeeds::kFailed), .untold = kErrno};
constexpr DirtySays kChangedRow = {
    .needs = static_cast<int64_t>(DirtyNeeds::kChanged)};

#ifdef DIRTY_BEFORE
constexpr InodeId kId = 2;
#else
constexpr InodeId kId = 4;
#endif
#ifdef FAILED_BEFORE
constexpr const DirtySays *absl_nullable kBefore = &kFailedRow;
#elif defined(DIRTY_BEFORE)
constexpr const DirtySays *absl_nullable kBefore = &kChangedRow;
#else
constexpr const DirtySays *absl_nullable kBefore = nullptr;
#endif

// Whether what is called does what it is for.
#ifdef CHANGED_SINCE
constexpr bool kClears = false;
#else
constexpr bool kClears = true;
#endif

#ifdef MARK_FAILED
constexpr const DirtySays *absl_nullable kAfter = &kFailedRow;
absl::StatusOr<bool> Run(Context &ctx) {
  absl::Status marked = MarkSyncFailed(ctx, kId, kErrno);
  if (!marked.ok()) return marked;
  return true;
}
#elif defined(MARK_STORE)
constexpr DirtySays kWrittenRow = {
    .needs = static_cast<int64_t>(DirtyNeeds::kWritten)};
constexpr const DirtySays *absl_nullable kAfter =
    kBefore == &kFailedRow ? kBefore : &kWrittenRow;
absl::StatusOr<bool> Run(Context &ctx) {
  absl::Status marked = MarkUnseenStore(ctx, kId);
  if (!marked.ok()) return marked;
  return true;
}
#else
constexpr const DirtySays *absl_nullable kAfter =
    kBefore == &kFailedRow || !kClears ? kBefore : nullptr;
absl::StatusOr<bool> Run(Context &ctx) {
  ObjectSnapshot before = BeginObjectSync(ctx);
#ifdef CHANGED_SINCE
  AdvanceGuard(ctx, kId);
#endif
  return ClearSynced(ctx, before, kId);
}
#endif

// Checks the row of the inode, in World() and in another connection, which
// reads the files, and that the dirty one of the root is as it was.
void CheckRow(const DirtySays *absl_nullable row) {
  Check(DirtyRowIs(World(), kId, row) && DirtyRowIs(Reader(), kId, row),
        "its-dirty-row");
  Check(DirtyRowIs(World(), kRootInode, &kChangedRow) &&
            DirtyRowIs(Reader(), kRootInode, &kChangedRow),
        "another-dirty-row");
#ifdef MARK_STORE
  // A mutation's row stays one, and no other is made.
  for (Context *ctx : {&World(), &Reader()}) {
    absl::StatusOr<bool> mutation = HasMutationMark(*ctx, kId);
    Check(mutation.ok() && *mutation == (kBefore != nullptr), "its-reason");
  }
#endif
}

// Not covered: what harness_get_row.cc does not; the number of a row, whether
// it is carried, and its reason but that MarkUnseenStore's new one is no
// mutation's; a call in an open transaction, as MarkUnseenStore is made;
// ClearSynced of a row that needs less than kChanged or that says kWritten; a
// second failure of one file; and with FAILED_BEFORE, the one failure that
// os_ghost.h names (mark_kept_locked).
void Prove() {
  Context &ctx = World();
#ifdef FAILED_BEFORE
  absl::Status marked = MarkSyncFailed(ctx, kId, kErrno);
  Check(marked.ok(), "the-earlier-failure");
#endif
  g_os.fail_at = CrucibleInt64("the call that fails");
  g_os.armed = true;
  absl::StatusOr<bool> done = Run(ctx);
  g_os.armed = false;
#ifdef FAILED_BEFORE
  // The read after the earlier failure moves a read mark.
  CrucibleAssume(g_os.mark_kept_locked ? 0 : 1,
                 "not that a read mark stays locked", 0);
#endif
#ifdef MARK_FAILED
  Check(ctx.dirty.unrecorded_failures.contains(kId) != done.ok(),
        "what-is-to-be-marked");
  Check(UntoldWriteError(ctx, kId) == kErrno, "what-the-opens-are-told");
#endif
  if (!done.ok()) {
    Check(g_os.failed && !absl::IsNotFound(done.status()),
          "an-error-with-no-failure");
    CheckRow(kBefore);
#ifdef VACUITY_REFUSE
    Check(false, "vacuity-refuse");
#endif
    return;
  }
  Check(*done == kClears, "nothing-changed-it");
  CheckRow(kAfter);
#if !defined(MARK_FAILED) && !defined(MARK_STORE)
  Check(ctx.dirty.durable.contains(kId) != kClears, "still-known-as-durable");
#endif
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
