// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the stand-in of //tools/parser_proof says of ClearDirty
// (dcfs/metadata_cache.cc), the end of a sync point, over the real SQLite. Once
// it says OK, the dirty row of the root, which the sync covers, is gone; that
// of a file is gone too, but for each reason to keep it (Case); and it says how
// many went. A run is of every case; or, with A_CALL_FAILS, of a file that is
// open for writing, while any one system call fails with EIO: without OK all is
// as it was.
#include <cerrno>
#include <cstdint>
#include <span>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "bedrock/proof/crucible.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"
#include "tools/sqlite_proof/proof_only/os_ghost.h"

namespace dcfs {
namespace {

// What is so of the file, inode 2, at the end of the sync.
enum class Case : uint8_t {
  kCovered,
  // For writing, since the sync began: no sync is due for it.
  kOpen,
  // When the sync began.
  kWasOpen,
  // Since then.
  kChanged,
  // A change of it has not ended.
  kInFlight,
  // Its fsync has failed: no sync clears its row, nor is one due for it.
  kFailed,
  // What changed since then is no longer known, so every row stays.
  kForgotten,
};

constexpr InodeId kId = 2;
constexpr DirtySays kDirtyRow = {
    .needs = static_cast<int64_t>(DirtyNeeds::kChanged)};
constexpr int kErrno = ENOSPC;
constexpr DirtySays kFailedRow = {
    .needs = static_cast<int64_t>(DirtyNeeds::kFailed), .untold = kErrno};

// Checks the rows of both, in World() and in another connection, which reads
// the files.
void CheckBoth(const DirtySays *absl_nullable root,
               const DirtySays *absl_nullable file) {
  Check(DirtyRowIs(World(), kRootInode, root) &&
            DirtyRowIs(Reader(), kRootInode, root),
        "the-roots-row");
  Check(DirtyRowIs(World(), kId, file) && DirtyRowIs(Reader(), kId, file),
        "the-files-row");
}

// Makes it so, but for a failure, after the sync began.
template <Case kCase>
void HappenSince(Context &ctx, SyncSnapshot &synced,
                 std::vector<InodeId> &open) {
  if constexpr (kCase == Case::kOpen) open.push_back(kId);
  if constexpr (kCase == Case::kWasOpen) synced.open_for_write.push_back(kId);
  if constexpr (kCase == Case::kChanged) AdvanceGuard(ctx, kId);
  if constexpr (kCase == Case::kInFlight) ++ctx.fills.inflight[kId];
  if constexpr (kCase == Case::kForgotten) {
    ctx.fills.floor = synced.fills.seq + 1;
  }
}

template <Case kCase>
void ProveOf() {
  Context &ctx = World();
  if constexpr (kCase == Case::kFailed) {
    absl::Status marked = MarkSyncFailed(ctx, kId, kErrno);
    Check(marked.ok(), "the-failure-before");
  }
  ctx.dirty.durable[kId] = DirtyNeeds::kChanged;
  ctx.dirty.any = true;
  // The rows of the setup have lower numbers.
  uint64_t seq = ++ctx.dirty.seq;
  ctx.fills.touched.clear();
  SyncSnapshot synced = BeginSync(ctx);
  std::vector<InodeId> open;
  absl::flat_hash_set<int64_t> open_for_write = {kId};
  if constexpr (kCase == Case::kOpen) ctx.open_for_write = &open_for_write;
  HappenSince<kCase>(ctx, synced, open);
  constexpr bool kFileStays = kCase != Case::kCovered;
  constexpr DirtySays kFileRow =
      kCase == Case::kFailed ? kFailedRow : kDirtyRow;
  constexpr bool kRootStays = kCase == Case::kForgotten;
  constexpr int64_t kUntouched = -1;
  int64_t cleared = kUntouched;
  g_os.armed = true;
  absl::Status done = ClearDirty(ctx, synced, open, &cleared);
  g_os.armed = false;
  if (!done.ok()) {
    Check(g_os.failed && !absl::IsNotFound(done), "an-error-with-no-failure");
    Check(cleared == kUntouched && ctx.dirty.seq == seq && ctx.dirty.any &&
              ctx.dirty.durable.contains(kId),
          "changed-after-an-error");
    CheckBoth(&kDirtyRow, &kFileRow);
#ifdef VACUITY_REFUSE
    Check(false, "vacuity-refuse");
#endif
    return;
  }
  Check(cleared == (kRootStays ? 0 : 1) + (kFileStays ? 0 : 1), "how-many");
  constexpr bool kDrives = kCase != Case::kOpen && kCase != Case::kFailed;
  Check(ctx.dirty.any == (kFileStays && kDrives), "whether-a-sync-is-due");
  Check(ctx.dirty.seq > seq && ctx.dirty.durable.empty(), "the-next-rows");
  CheckBoth(kRootStays ? &kDirtyRow : nullptr,
            kFileStays ? &kFileRow : nullptr);
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
}

// Not covered: what harness_get_row.cc does not; a dirty row of an access time
// or of a written file, or one that is newer than the sync; the
// number that a row takes that stays; more than one open file; a file kept for
// a hold (unmarked_holds, dead_held); and with a failed call, the other cases.
void Prove() {
#ifdef A_CALL_FAILS
  g_os.fail_at = CrucibleInt64("the call that fails");
  ProveOf<Case::kOpen>();
#else
  g_os.fail_at = INT64_MAX;
  if (CrucibleInt8("covered") != 0) {
    ProveOf<Case::kCovered>();
  } else if (CrucibleInt8("open") != 0) {
    ProveOf<Case::kOpen>();
  } else if (CrucibleInt8("was open") != 0) {
    ProveOf<Case::kWasOpen>();
  } else if (CrucibleInt8("changed") != 0) {
    ProveOf<Case::kChanged>();
  } else if (CrucibleInt8("in flight") != 0) {
    ProveOf<Case::kInFlight>();
  } else if (CrucibleInt8("failed") != 0) {
    ProveOf<Case::kFailed>();
  } else {
    ProveOf<Case::kForgotten>();
  }
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
