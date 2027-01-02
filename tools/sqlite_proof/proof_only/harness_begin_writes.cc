// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the stand-in of //tools/parser_proof says of BeginWrites
// (dcfs/metadata_cache.cc), over the real SQLite, while any one system call
// fails with EIO, or none. Once it says OK, the file is held for writing with
// no copy of its attributes, these and its capability are not known, it is
// dirty as written, and in flight; all is synced, but with DIRTY_BEFORE.
// Without OK all is as it was. Of a file that is not dirty; with COPY_BEFORE,
// held with a copy; with DIRTY_BEFORE, dirty and held for writing; with NO_ROW,
// without a row: NotFound. With STORE_BEFORE dirty by a store that nobody saw,
// and with FAILED_BEFORE for a failed fsync, which it stays, with the errno.
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/proof/crucible.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"
#include "tools/sqlite_proof/proof_only/os_ghost.h"

namespace dcfs {
namespace {

#ifdef DIRTY_BEFORE
constexpr InodeId kId = kHeld;
constexpr bool kDirtyBefore = true;
#elif defined(NO_ROW)
constexpr InodeId kId = 5;
constexpr bool kDirtyBefore = false;
#else
constexpr InodeId kId = 4;
constexpr bool kDirtyBefore = false;
#endif
// The calls that may fail, from the first to before the end: with one past the
// end none does.
#ifdef EARLY_CALLS
constexpr int64_t kFirstCall = 0;
constexpr int64_t kEndOfCalls = 6;
#elif defined(LATE_CALLS)
constexpr int64_t kFirstCall = 6;
constexpr int64_t kEndOfCalls = INT64_MAX;
#else
constexpr int64_t kFirstCall = 0;
constexpr int64_t kEndOfCalls = INT64_MAX;
#endif

[[maybe_unused]] constexpr DirtySays kChangedRow = {
    .needs = static_cast<int64_t>(DirtyNeeds::kChanged)};
[[maybe_unused]] constexpr DirtySays kWrittenRow = {
    .needs = static_cast<int64_t>(DirtyNeeds::kWritten)};
// Another errno than the failing call's.
[[maybe_unused]] constexpr DirtySays kFailedRow = {
    .needs = static_cast<int64_t>(DirtyNeeds::kFailed), .untold = ENOSPC};
#ifdef FAILED_BEFORE
constexpr const DirtySays *absl_nullable kBefore = &kFailedRow;
#elif defined(STORE_BEFORE)
constexpr const DirtySays *absl_nullable kBefore = &kWrittenRow;
#else
constexpr const DirtySays *absl_nullable kBefore =
    kDirtyBefore ? &kChangedRow : nullptr;
#endif

#ifndef NO_ROW
#ifdef COPY_BEFORE
constexpr bool kCopyBefore = true;
#else
constexpr bool kCopyBefore = false;
#endif
constexpr const DirtySays *absl_nullable kAfter =
    kBefore == &kFailedRow ? kBefore : &kWrittenRow;
constexpr WorldRow kRow = kWorldRows[static_cast<size_t>(kId) - 1];

// Whether `all` has the inode, if `held`, as one held for writing or not.
bool Has(std::span<const HeldRow> all, bool held, bool written) {
  bool found = false;
  for (const HeldRow &one : all) {
    if (one.id == kId) found = one.written == written;
  }
  return found == held;
}

// Whether the inode is held in `ctx` as it was before, or as it is after.
bool HoldIs(Context &ctx, bool after) {
  bool held = after || kCopyBefore || kDirtyBefore;
  bool written = after || kDirtyBefore;
  absl::StatusOr<std::vector<HeldRow>> all = ListHeld(ctx);
  bool listed = all.ok() && Has(*all, held, written);
  absl::StatusOr<std::optional<CachedAttr>> copy = HeldCopy(ctx, kId);
  if (!copy.ok() || copy->has_value() != held) return false;
  if (!held) return listed;
  return listed &&
         (written ? !(*copy)->valid : Is(**copy, kRow, /*marked=*/false));
}

// Whether it is known of the inode that `row` is on the disk, or of none if
// null.
bool DurableIs(const Context &ctx, const DirtySays *absl_nullable row) {
  auto durable = ctx.dirty.durable.find(kId);
  if (durable == ctx.dirty.durable.end()) return row == nullptr;
  return row != nullptr && static_cast<int64_t>(durable->second) == row->needs;
}

// Checks what the database says, in World() and in another connection, which
// reads the files.
void CheckInode(bool after) {
  bool marked = after || kCopyBefore;
  Check(Says(World(), kRow, marked) && Says(Reader(), kRow, marked), "its-row");
  Check(HoldIs(World(), after) && HoldIs(Reader(), after), "its-hold");
  Check(HasCapability(World(), kId, !after) &&
            HasCapability(Reader(), kId, !after),
        "its-capability");
  const DirtySays *absl_nullable row = after ? kAfter : kBefore;
  Check(DirtyRowIs(World(), kId, row) && DirtyRowIs(Reader(), kId, row),
        "its-dirty-row");
}
#endif

// Not covered: what harness_get_row.cc does not; the other inodes; the names,
// the other xattrs, and what a dirty row says else (its reason, its number);
// xattrs that a change can only remove; the names forgotten that it gives back;
// and an open transaction.
void Prove() {
  AssertMayWaitForDisk();
  Context &ctx = World();
  // As after a sync point, so that what sets it is seen.
  ctx.dirty.any = false;
  g_os.fail_at = CrucibleInt64("the call that fails");
  CrucibleAssume(static_cast<uint8_t>(g_os.fail_at >= kFirstCall &&
                                      g_os.fail_at < kEndOfCalls),
                 "one of the calls of this run", 0);
  g_os.armed = true;
  absl::StatusOr<Mutation> begun =
      BeginWrites(ctx, kId, {.changed = kChangedByWrites, .removed = {}});
  g_os.armed = false;
  Check(!ctx.db.InTransaction(), "left-open");
#ifdef NO_ROW
  Check(!begun.ok(), "begun-without-a-row");
  Check(g_os.failed || absl::IsNotFound(begun.status()), "not-not-found");
  Check(ctx.fills.inflight.empty() && !ctx.dirty.durable.contains(kId),
        "remembered-after-an-error");
  Check(DirtyRowIs(ctx, kId, kBefore) && DirtyRowIs(Reader(), kId, kBefore),
        "its-dirty-row");
#ifdef VACUITY_REFUSE
  Check(false, "vacuity-refuse");
#endif
#else
  if (!begun.ok()) {
    Check(g_os.failed && !absl::IsNotFound(begun.status()),
          "an-error-with-no-failure");
    Check(ctx.fills.inflight.empty(), "in-flight-after-an-error");
    Check(DurableIs(ctx, kDirtyBefore ? kBefore : nullptr),
          "durable-after-an-error");
    CheckInode(/*after=*/false);
#ifdef VACUITY_REFUSE
    Check(false, "vacuity-refuse");
#endif
    return;
  }
  Check(kDirtyBefore || AllSynced(), "ok-before-the-sync");
  Check(begun->Owns(kId), "not-in-flight");
  Check(ctx.dirty.any, "no-sync-point-is-due");
  CheckInode(/*after=*/true);
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
#endif
}

}  // namespace

void EndOfSetup() {
#ifdef COPY_BEFORE
  Check(HoldInode(World(), kId).ok(), "setup: a hold with a copy");
#endif
#ifdef FAILED_BEFORE
  Check(MarkSyncFailed(World(), kId, ENOSPC).ok(), "setup: a failed fsync");
#endif
#ifdef STORE_BEFORE
  Check(MarkUnseenStore(World(), kId).ok(), "setup: a store");
#endif
}

}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
