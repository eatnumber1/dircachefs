// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a sync point that fsyncs each object does with a directory's row
// (dcfs/sync_point.cc, as it is: LookAtDirectory, with Sync, FsyncAndClear, Try
// and NoteFailure), for crux-llvm, over the stubs of whose turn it is
// (sync_turn_stubs.cc) and of the calls on the object (sync_object_stubs.cc).

// Proved, for any row and bounds, any directory whose turn it is, any answers
// of the calls, and changes by other requests while each of them waits. A row
// that is not due is left alone, and so is one whose turn has not come; an old
// change that is left so is remembered, for the names below it. Otherwise the
// directory whose turn it is, the row's own or one above, is opened as a
// directory and fsynced, and it alone is not tried again. Its row goes only
// after an fsync that began after its last change, returned 0, and after which
// the filesystem still ran.

// One whose fsync fails keeps its row, which is marked if the filesystem tells
// of a failure once, and the point tells of it. The point comes back to the row
// it looked at, and ends only if the filesystem has stopped or a statement of
// the database fails.

// Not covered: whose turn it is, and that its names are durable
// (harness_sync_top_dirty.cc); that the point tells of a directory whose name
// it cannot find; and what harness_sync_file.cc leaves out.
#include <fcntl.h>
#include <sys/stat.h>

#include <cstdint>
#include <type_traits>

#include "absl/random/random.h"
#include "bedrock/sqlite.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/sync_point.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/sync_object_ghost.h"
#include "tools/parser_proof/sync_point_ghost.h"
#include "tools/parser_proof/sync_turn_ghost.h"

namespace dcfs {
namespace {

// The private members of SyncPoint: an explicit instantiation may name them
// ([temp.spec.general]/6), and its friend hands them out.
template <typename Tag, auto member>
struct Exposed {
  friend constexpr auto Of(Tag) { return member; }
};
struct LookAtDirectoryTag {};
constexpr auto Of(LookAtDirectoryTag);
template struct Exposed<LookAtDirectoryTag, &SyncPoint::LookAtDirectory>;
struct BeganTag {};
constexpr auto Of(BeganTag);
template struct Exposed<BeganTag, &SyncPoint::began_>;
struct AfterTag {};
constexpr auto Of(AfterTag);
template struct Exposed<AfterTag, &SyncPoint::after_>;
struct TriedTag {};
constexpr auto Of(TriedTag);
template struct Exposed<TriedTag, &SyncPoint::tried_>;
struct DirectoryLeftTag {};
constexpr auto Of(DirectoryLeftTag);
template struct Exposed<DirectoryLeftTag, &SyncPoint::directory_left_>;

// A T that is never constructed, for a reference that nothing looks behind.
template <typename T>
union Storage {
  Storage() : none() {}
  Storage(const Storage &) = delete;
  Storage &operator=(const Storage &) = delete;
  Storage(Storage &&) = delete;
  Storage &operator=(Storage &&) = delete;
  ~Storage() {}
  char none;
  T value;
};

// The walk's place before the row.
constexpr InodeId kBefore = 3;

// Any row of a directory there may be: the clock gives no row a seq of 0.
DirtyRow AnyRow(InodeId id) {
  DirtyRow row = {.id = id,
                  .mode = S_IFDIR,
                  .needs = static_cast<DirtyNeeds>(Any32("needs")),
                  .seq = Any64("seq"),
                  .reason = static_cast<DirtyReason>(Any32("reason"))};
  Assume(row.needs >= DirtyNeeds::kCreated && row.needs <= DirtyNeeds::kFailed);
  Assume(row.reason >= DirtyReason::kMutation &&
         row.reason <= DirtyReason::kStore);
  Assume(row.seq != 0 && row.seq != kFailedDirectory);
  return row;
}

void AnyObject() {
  g_object.clock = Any64("clock");
  g_object.last_change = Any64("last-change");
  g_object.table_clock = Any64("table-clock");
  constexpr uint64_t kFar = uint64_t{1} << 63;
  Assume(g_object.clock < kFar);
  Assume(g_object.last_change <= g_object.clock);
}

// What the point tells of the directory whose turn it was.
void CheckFailure(const SyncPoint &point, const DirtyRow &turn) {
  bool failed = g_object.unopened ? !g_object.gone && !g_object.may_be_gone
                                  : g_object.fsynced && !g_object.synced;
  Check(point.object_failure().ok() == !failed, "failure-not-told");
  Check(point.may_be_gone().empty() == !g_object.may_be_gone, "may-be-gone");
  bool only_once = turn.needs == DirtyNeeds::kWritten || g_object.tells_once;
  if (g_object.fsynced && !g_object.synced && only_once) {
    Check(g_object.marked, "failed-not-marked");
  }
}

template <typename Looked>
void CheckSynced(const SyncPoint &point, const DirtyRow &row, Looked looked) {
  Check(looked == Looked::kSynced, "synced-but-not-told");
  Check(point.*Of(AfterTag()) == kBefore, "walk-goes-past");
  const auto &tried = point.*Of(TriedTag());
  // (Were both in it, the set would grow, which crux cannot follow: red too.)
  Check(row.id == kSyncedObject || !tried.contains(row.id),
        "one-below-taken-for-tried");
  Check(tried.contains(kSyncedObject), "tried-again");
  CheckFailure(point,
               row.id == kSyncedObject ? row : DirtyRow{.mode = S_IFDIR});
}

template <typename Looked>
void CheckPassed(const SyncPoint &point, const DirtyRow &row, Looked looked) {
  Check(looked == Looked::kPassedOne, "looked");
  Check(point.*Of(AfterTag()) == row.id, "walk-stays");
  const auto &tried = point.*Of(TriedTag());
  Check(!tried.contains(kSyncedObject) && !tried.contains(row.id),
        "tried-though-passed");
}

void Prove(InodeId looked_at) {
  DirtyBounds old = {.mutation = Any64("old"), .atime = Any64("old-atime")};
  g_object = {};
  g_turn = {.looked_at = looked_at, .old_mutation = old.mutation};
  SyncPoint point(old);
  uint64_t began = Any64("table-clock-then");
  [[maybe_unused]] uint64_t fills = Any64("fills");
  point.*Of(BeganTag()) = {.fills = {.seq = fills}, .seq = began};
  AnyObject();
  bool left_before = Either("directory-left");
  point.*Of(DirectoryLeftTag()) = left_before;
  point.*Of(AfterTag()) = kBefore;

  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  Storage<Context> ctx;
  new (&ctx.value) Context{.db = db.value,
                           .mounts = mounts.value,
                           .rng = numbers.value,
                           // Not the first, so that no clock is read for it.
                           .first_backing_call = "an earlier call"};

  DirtyRow row = AnyRow(looked_at);
  uint64_t bound = row.reason == DirtyReason::kAtime ? old.atime : old.mutation;
  bool due = row.needs != DirtyNeeds::kFailed && row.seq <= bound;

  auto looked = (point.*Of(LookAtDirectoryTag()))(ctx.value, row);

  Check(g_turn.asked == due, "turn-of-what-is-not-due");
  Check(g_object.opens == (g_turn.given ? 1 : 0), "opens");
  if (g_object.asked) {
    Check((g_object.flags & O_DIRECTORY) != 0, "opened-as-no-directory");
  }
  Check(looked.ok() ==
            (!g_turn.failed && !g_object.stopped && !g_object.statement_failed),
        "stops");
  Check(point.cleared() == (g_object.cleared ? 1 : 0), "count");
  bool left = point.*Of(DirectoryLeftTag());
  // (harness_sync_decisions.cc, ProveOldChange.)
  bool old_change = row.reason == DirtyReason::kMutation &&
                    (row.seq <= began || row.needs == DirtyNeeds::kFailed);
  if (looked.ok() && g_turn.given) {
    Check(left == left_before, "left-though-synced");
    CheckSynced(point, row, *looked);
  }
  if (looked.ok() && !g_turn.given) {
    Check(left == (left_before || old_change), "old-change-left");
    CheckPassed(point, row, *looked);
  }
#ifdef VACUITY_ACCEPT
  // The rarest: of one that has changed since the point began.
  if (looked.ok() && g_object.cleared && g_object.last_change > fills) {
    Check(false, "vacuity-accept");
  }
#endif
#ifdef VACUITY_REFUSE
  if (looked.ok() && g_object.marked) Check(false, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove(ABOVE ? dcfs::kAnotherObject : dcfs::kSyncedObject);
  return 0;
}
