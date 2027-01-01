// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the stand-ins of //tools/parser_proof say of the holds of open files
// (dcfs/metadata_cache.cc), over the real SQLite: of the call that a macro
// names. OK is of an inode that is then held, or no longer, or of one without a
// row, of which nothing is written. HoldInode also makes its attributes
// unknown, and keeps a copy of those that were known. An error is of a call
// that failed. The others are as they were, and without OK all are. Three runs
// of each: of every nodeid; and, with A_CALL_FAILS, of one inode, while any one
// system call of SQLite's fails with EIO; and again of one whose copy is there.
// With DURABLE, MarkHeld's OK is of a hold that is synced.
#include <cstddef>
#include <optional>
#include <span>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/proof/crucible.h"
#include "bedrock/sqlite.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"
#include "tools/sqlite_proof/proof_only/os_ghost.h"

namespace dcfs {
namespace {

// What is held of an inode: whether it is, for writing, and with a copy.
struct Hold {
  bool held = false;
  bool written = false;
  bool copied = false;
};

// With COPY_BEFORE, inode 4 is held, with a copy, and so its attributes are not
// current.
#ifdef COPY_BEFORE
constexpr InodeId kCopied = 4;
#else
constexpr InodeId kCopied = 0;
#endif

constexpr Hold HoldBefore(const WorldRow &row) {
  return {.held = row.id == kHeld || row.id == kCopied,
          .written = row.id == kHeld,
          .copied = row.id == kCopied};
}

// Of MarkHeld's commit.
#ifdef DURABLE
constexpr sqlite3::Durability kDurability = sqlite3::Durability::kSync;
#else
[[maybe_unused]] constexpr sqlite3::Durability kDurability =
    sqlite3::Durability::kNormal;
#endif

// Run: the call. HoldAfter: what it is to leave of `row`, its own.
#ifdef HOLD_INODE
constexpr bool kMarks = true;
absl::Status Run(InodeId id) { return HoldInode(World(), id); }
constexpr Hold HoldAfter(const WorldRow &row) {
  return {.held = true,
          .written = row.id == kHeld,
          .copied = row.valid && row.id != kCopied};
}
#elif defined(MARK_HELD)
constexpr bool kMarks = false;
absl::Status Run(InodeId id) { return MarkHeld(World(), id, kDurability); }
constexpr Hold HoldAfter(const WorldRow &row) {
  return {.held = true, .copied = row.id == kCopied};
}
#elif defined(MARK_WRITTEN_HELD)
constexpr bool kMarks = false;
absl::Status Run(InodeId id) { return MarkWrittenHeld(World(), id); }
constexpr Hold HoldAfter(const WorldRow &) {
  return {.held = true, .written = true};
}
#elif defined(END_WRITTEN_HOLD)
constexpr bool kMarks = false;
// An open of the last run holds the inode still.
absl::Status Run(InodeId id) {
  World().dead_held.insert(id);
  return EndWrittenHold(World(), id);
}
constexpr Hold HoldAfter(const WorldRow &row) {
  return {.held = true, .copied = row.id == kCopied};
}
#elif defined(END_HOLD)
constexpr bool kMarks = false;
absl::Status Run(InodeId id) { return EndHold(World(), id); }
constexpr Hold HoldAfter(const WorldRow &) { return {}; }
#endif

#ifdef A_CALL_FAILS
#if (defined(END_HOLD) || defined(END_WRITTEN_HOLD)) && !defined(COPY_BEFORE)
constexpr WorldRow kOne = kWorldRows[static_cast<size_t>(kHeld) - 1];
#else
constexpr WorldRow kOne = kWorldRows.back();
#endif
#endif

// Whether `all` has `hold` of inode `id`.
bool Has(std::span<const HeldRow> all, InodeId id, const Hold &hold) {
  bool held = false;
  bool written = false;
  for (const HeldRow &one : all) {
    if (one.id != id) continue;
    held = true;
    written = one.written;
  }
  return held == hold.held && written == hold.written;
}

// The hold that `row` has once the call has changed inode `done`, or 0.
constexpr Hold HoldOf(const WorldRow &row, InodeId done) {
  return row.id == done ? HoldAfter(row) : HoldBefore(row);
}

// Whether `ctx` has `hold` of `row`, and no hold more than those there are to
// be.
bool HoldIs(Context &ctx, const WorldRow &row, InodeId done) {
  size_t holds = 0;
  for (const WorldRow &each : kWorldRows) {
    if (HoldOf(each, done).held) ++holds;
  }
  absl::StatusOr<std::vector<HeldRow>> all = ListHeld(ctx);
  return all.ok() && all->size() == holds &&
         Has(*all, row.id, HoldOf(row, done));
}

bool CopyIs(Context &ctx, const WorldRow &row, const Hold &hold) {
  absl::StatusOr<std::optional<CachedAttr>> copy = HeldCopy(ctx, row.id);
  if (!copy.ok() || copy->has_value() != hold.held) return false;
  if (!hold.held) return true;
  return hold.copied ? Is(**copy, row, /*marked=*/false) : !(*copy)->valid;
}

// Checks `rows`, in World() and in another connection, which reads the files:
// `done` is the inode that the call has changed, or 0.
void CheckHolds(std::span<const WorldRow> rows, InodeId done) {
  for (const WorldRow &row : rows) {
    Hold hold = HoldOf(row, done);
    Check(HoldIs(World(), row, done) && HoldIs(Reader(), row, done), "a-hold");
    Check(CopyIs(World(), row, hold) && CopyIs(Reader(), row, hold), "a-copy");
  }
  CheckRows(rows, kMarks && done != 0 ? done : kCopied);
}

// Not covered: what harness_get_row.cc does not; the names, the other tables
// and what GetAttr does not read; a call in an open transaction, as
// MarkWrittenHeld, EndHold and EndWrittenHold are made; and with a failed call,
// any other inode.
void Prove() {
#ifdef A_CALL_FAILS
  std::span<const WorldRow> rows(&kOne, 1);
  InodeId id = kOne.id;
  g_os.fail_at = CrucibleInt64("the call that fails");
  g_os.armed = true;
#else
  std::span<const WorldRow> rows = kWorldRows;
  InodeId id = CrucibleInt64("id");
#endif
  absl::Status done = Run(id);
  g_os.armed = false;
  if (!done.ok()) {
    Check(g_os.failed && !absl::IsNotFound(done), "an-error-with-no-failure");
    CheckHolds(rows, /*done=*/0);
#ifdef VACUITY_REFUSE
    Check(false, "vacuity-refuse");
#endif
    return;
  }
  CheckHolds(rows, id);
#ifdef DURABLE
  Check(AllSynced(), "ok-before-the-sync");
#endif
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
}

}  // namespace

#ifdef COPY_BEFORE
void EndOfSetup() {
  Check(HoldInode(World(), kCopied).ok(), "setup: a hold with a copy");
}
#endif

}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
