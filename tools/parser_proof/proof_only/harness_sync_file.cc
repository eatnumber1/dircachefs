// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a sync point that fsyncs each object does with the row of one that is no
// directory (dcfs/sync_point.cc, as it is: LookAtOther, with Sync,
// FsyncAndClear, Try, FileNameDurable and NoteFailure), for crux-llvm, over the
// stubs of the calls on the object (sync_object_stubs.cc) and of its names
// (sync_point_stubs.cc).

// Proved, for any row, bounds and names, any answers of the calls, and changes
// by other requests while each of them waits. The row goes only after an fsync
// that began after the object's last change, returned 0, and after which the
// filesystem still ran; and only if every name the object has in a directory
// known to hold it, or in any if none is known, was durable before. A row that
// is not due, or of a file that is being written to, is left alone. On NFS a
// file's row stays after its fsync too, and is noted for the point's syncfs.

// A file whose fsync fails keeps its row, which is marked, and the point tells
// of it; so does one that cannot be opened, unless it is gone. The point goes
// on past each, and ends only if the filesystem has stopped or a statement of
// the database fails. A row with no inode goes with those found durable.

// Not covered: the syncfs on NFS and what goes after it (SyncPointOnNfsTest in
// dcfs/dir_cache_fs_sync_test.cc); that the kernel keeps what fsync(2)
// promises; a failed write that another request is told of meanwhile, whose
// mark keeps the row; a change in flight all the while, which is ClearSynced's
// to see to; stores that no request tells of, through a mapping of a closed
// file; and that the row of an object that cannot be fsynced (a symlink) is
// left to its directory's.
#include <sys/stat.h>

#include <cstdint>
#include <type_traits>
#include <vector>

#include "absl/random/random.h"
#include "bedrock/sqlite.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/sync_point.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/sync_object_ghost.h"
#include "tools/parser_proof/sync_point_ghost.h"

namespace dcfs {
namespace {

// The private members of SyncPoint: an explicit instantiation may name them
// ([temp.spec.general]/6), and its friend hands them out.
template <typename Tag, auto member>
struct Exposed {
  friend constexpr auto Of(Tag) { return member; }
};
struct LookAtOtherTag {};
constexpr auto Of(LookAtOtherTag);
template struct Exposed<LookAtOtherTag, &SyncPoint::LookAtOther>;
struct BeganTag {};
constexpr auto Of(BeganTag);
template struct Exposed<BeganTag, &SyncPoint::began_>;
struct AfterTag {};
constexpr auto Of(AfterTag);
template struct Exposed<AfterTag, &SyncPoint::after_>;
struct CoveredTag {};
constexpr auto Of(CoveredTag);
template struct Exposed<CoveredTag, &SyncPoint::covered_>;
struct FsyncedTag {};
constexpr auto Of(FsyncedTag);
template struct Exposed<FsyncedTag, &SyncPoint::fsynced_>;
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

// Any row there may be in the table: the clock gives no row a seq of 0.
DirtyRow AnyRow() {
  DirtyRow row = {.id = kSyncedObject,
                  .mode = Any32("mode"),
                  .needs = static_cast<DirtyNeeds>(Any32("needs")),
                  .seq = Any64("seq"),
                  .reason = static_cast<DirtyReason>(Any32("reason"))};
  Assume(row.needs >= DirtyNeeds::kCreated && row.needs <= DirtyNeeds::kFailed);
  Assume(row.reason >= DirtyReason::kMutation &&
         row.reason <= DirtyReason::kStore);
  Assume(row.seq != 0 && row.seq != kFailedDirectory);
  return row;
}

ObjectSnapshot AnyNames() {
  ObjectSnapshot began = {.fills = {.seq = Any64("fills")},
                          .seq = Any64("table-clock-then")};
  g_sync.fills = began.fills.seq;
  g_sync.pruned = Either("pruned");
  g_sync.kept = Either("kept");
  g_sync.holders_refused = Either("holders-refused");
  for (GhostHolder &holder : g_sync.holders) {
    holder = {.known = Either("known"),
              .row = Either("row"),
              .failed = Either("failed-holder"),
              .seq = Any64("holder-seq")};
    Assume(holder.seq != 0 && holder.seq != kFailedDirectory);
  }
  return began;
}

// `began`: the guards' clock as the point began.
void AnyObject(uint64_t began) {
  g_object.clock = Any64("clock");
  g_object.last_change = Any64("last-change");
  g_object.table_clock = Any64("table-clock");
  constexpr uint64_t kFar = uint64_t{1} << 63;
  Assume(g_object.clock < kFar);
  Assume(g_object.last_change <= g_object.clock && began <= g_object.clock);
  g_sync.changed = g_object.last_change > began;
}

// Whether every name that the object has is durable (harness_sync_decisions.cc,
// NamesDurable: here once more, for all the directories).
bool AreNamesDurable(uint64_t began, bool directory_left) {
  bool any = false;
  bool all = true;
  for (const GhostHolder &holder : g_sync.holders) {
    any = any || holder.known;
    bool since = !holder.failed && holder.seq > began && !g_sync.changed;
    all = all && (!holder.known || !holder.row || since);
  }
  return any ? all : !directory_left && !g_sync.changed;
}

struct Expected {
  // Whether the row is due and nothing writes to its object, and whether that
  // object is a file whose names were durable.
  bool wanted = false;
  bool names_durable = false;
};

// `covered`: whether its row was put with those found durable. `goes_on`:
// whether the point goes on.
void CheckRow(const DirtyRow &row, const Expected &expected, bool covered) {
  Check(covered == (expected.wanted && row.mode == 0), "outlived-row");
  if (!expected.wanted) Check(!g_object.asked, "touched-though-undue");
  Check(g_object.opens <= 1, "a-second-open");
  if (g_object.asked) {
    Check(S_ISREG(row.mode), "fsynced-though-no-file");
    Check(expected.names_durable, "fsynced-before-its-names");
  }
  if (expected.wanted && S_ISREG(row.mode) && expected.names_durable &&
      !g_sync.pruned && !g_sync.holders_refused) {
    Check(g_object.asked, "due-but-passed");
  }
}

void CheckFailure(const SyncPoint &point) {
  bool failed = g_object.unopened ? !g_object.gone && !g_object.may_be_gone
                                  : g_object.fsynced && !g_object.synced;
  Check(point.object_failure().ok() == !failed, "failure-not-told");
  Check(point.may_be_gone().empty() == !g_object.may_be_gone, "may-be-gone");
}

// What the walk makes of it, which goes on past the row.
template <typename Looked>
void CheckGoesOn(const SyncPoint &point, const DirtyRow &row, bool covered,
                 Looked looked) {
  CheckFailure(point);
  Check(point.*Of(AfterTag()) == row.id, "walk-stays");
  bool did_something = covered || g_object.asked;
  Check(looked == (did_something ? Looked::kSynced : Looked::kPassedOne),
        "looked");
}

void Prove() {
  DirtyBounds old = {.mutation = Any64("old"), .atime = Any64("old-atime")};
  SyncPoint point(old);
  ObjectSnapshot began = AnyNames();
  AnyObject(began.fills.seq);
  point.*Of(BeganTag()) = began;
  bool directory_left = Either("directory-left");
  point.*Of(DirectoryLeftTag()) = directory_left;

  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  Storage<Context> ctx;
  new (&ctx.value) Context{.db = db.value,
                           .mounts = mounts.value,
                           .rng = numbers.value,
                           // Not the first, so that no clock is read for it.
                           .first_backing_call = "an earlier call"};

  bool on_nfs = Either("on-nfs");
  ctx.value.filesystem.syncfs_leaves_commits = on_nfs;

  DirtyRow row = AnyRow();
  uint64_t bound = row.reason == DirtyReason::kAtime ? old.atime : old.mutation;
  bool due = row.needs != DirtyNeeds::kFailed && row.seq <= bound;
  Expected expected = {
      .wanted = due && !g_sync.kept,
      .names_durable = AreNamesDurable(began.seq, directory_left)};

  auto looked = (point.*Of(LookAtOtherTag()))(ctx.value, row);

  bool covered = !(point.*Of(CoveredTag())).empty();
  CheckRow(row, expected, covered);
  bool refused = expected.wanted && S_ISREG(row.mode) && g_sync.holders_refused;
  bool stops = refused || g_object.stopped || g_object.statement_failed;
  Check(looked.ok() == !stops, "stops");
  if (g_object.fsynced && !g_object.synced && !g_object.statement_failed) {
    Check(g_object.marked, "failed-not-marked");
  }
  if (on_nfs) Check(!g_object.cleared, "cleared-before-the-syncfs");
  bool noted = !(point.*Of(FsyncedTag())).empty();
  Check(noted == (on_nfs && looked.ok() && g_object.synced),
        "synced-not-noted");
  Check(point.cleared() == (g_object.cleared ? 1 : 0), "count");
  if (looked.ok()) CheckGoesOn(point, row, covered, *looked);
#ifdef VACUITY_ACCEPT
  // The rarest: of a file that has changed since the point began.
  if (looked.ok() && g_object.cleared &&
      g_object.last_change > began.fills.seq) {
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
  dcfs::Prove();
  return 0;
}
