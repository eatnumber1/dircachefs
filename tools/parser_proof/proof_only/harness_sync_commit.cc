// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A whole sync point of one commit (dcfs/sync_point.cc, as it is, from its
// first Step to its last), over a dirty table of one row, for crux-llvm, over
// the stubs of the table and the commit (sync_commit_stubs.cc) and of the calls
// on the object (sync_object_stubs.cc).

// Proved, for a file that was written, changed or created and for a directory,
// any seq and bounds, any answers of the calls, and changes by other requests
// while each of them waits, writes among them. On ext4 a file that had only
// changed may be written, too, between the walk and the commit. The row goes
// only after a commit that began after the object's last change and returned 0,
// and only once it is known that the commit did not fail all the same: the
// filesystem was asked (btrfs), or a later change of dcfs's own succeeded
// (ext4). A written file's goes only if its data was written, on ext4 before
// the commit, and on btrfs with the file's own fsync after it.

// A row that failed, or fails in the point, never goes, and a file's whose call
// failed is marked, unless the database refuses that. With nothing due there is
// no commit, and there is never a second. The point ends, and a row that is due
// goes if nothing fails or changes. One that is too young, and not kept, is
// noted for the next point, by its reason and by whether it needs a call of its
// own (harness_sync_left.cc has what becomes of that).

// Not covered: more than one row, a row that outlived its inode (mode 0), one
// that failed in an earlier point, an earlier point that waits for its proof
// (SyncPoint's `unproved`), and what is left to a later one; a file that begins
// or stops being open for writing in the course of the point (IsKept).
#include <sys/stat.h>

#include <cstdint>
#include <type_traits>

#include "absl/random/random.h"
#include "absl/status/statusor.h"
#include "bedrock/sqlite.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/sync_point.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/sync_commit_ghost.h"
#include "tools/parser_proof/sync_object_ghost.h"
#include "tools/parser_proof/sync_point_ghost.h"

namespace dcfs {
namespace {

// The private member of SyncPoint that says where it is: an explicit
// instantiation may name it ([temp.spec.general]/6), and its friend hands it
// out.
template <typename Tag, auto member>
struct Exposed {
  friend constexpr auto Of(Tag) { return member; }
};
struct LookTag {};
constexpr auto Of(LookTag);
template struct Exposed<LookTag, &SyncPoint::Look>;
struct PartTag {};
constexpr auto Of(PartTag);
template struct Exposed<PartTag, &SyncPoint::part_>;
struct LeftWrittenTag {};
constexpr auto Of(LeftWrittenTag);
template struct Exposed<LeftWrittenTag, &SyncPoint::left_written_>;
struct LeftOthersTag {};
constexpr auto Of(LeftOthersTag);
template struct Exposed<LeftOthersTag, &SyncPoint::left_others_>;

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

// The most steps a point of one row takes: the file's data, the commit, and
// then, if the filesystem tells whether that failed, the file's fsync, the
// question, and the end.
constexpr int kMostSteps = TELLS ? 5 : 2;

void AnyState() {
  g_object = {};
  g_object.clock = Any64("clock");
  g_object.table_clock = Any64("table-clock");
  g_object.last_change = Any64("last-change");
  constexpr uint64_t kFar = uint64_t{1} << 63;
  Assume(g_object.clock < kFar);
  Assume(g_object.last_change <= g_object.clock);
  g_sync = {};
  g_sync.pruned = Either("pruned");
  g_sync.kept = Either("kept");
  g_commit = {};
  g_commit.holds_times = HOLDS_TIMES;
  g_commit.tells = TELLS;
  g_commit.row = {
      .id = kSyncedObject,
      .mode = MODE,
      .needs = DirtyNeeds::NEEDS,
      .seq = Any64("seq"),
      .reason = Either("atime") ? DirtyReason::kAtime : DirtyReason::kMutation};
  // The row was there when the point began.
  Assume(g_commit.row.seq != 0 && g_commit.row.seq <= g_object.table_clock);
}

struct Ran {
  bool ended = false;
  bool failed = false;
};

void Step(Context &ctx, SyncPoint &point, Ran &ran) {
  AssertMayWaitForDisk();
  // Not the first, so that no clock is read for it.
  Request state{.first_backing_call = "an earlier call"};
  if (ran.ended || ran.failed) return;
  absl::StatusOr<bool> more = point.Step(ctx, state);
  ran.failed = !more.ok();
  if (more.ok()) ran.ended = !*more && !point.AwaitsProof();
}

// The point as far as its commit, and then other requests, as where the walk's
// step ends at another row. `commit`: as `wait` below.
template <typename Part>
[[maybe_unused]] void RunToTheCommit(Context &ctx, SyncPoint &point,
                                     Part commit, Ran &ran) {
  // Not the first, so that no clock is read for it.
  Request state{.first_backing_call = "an earlier call"};
  // It begins, passes the row, and finds no other.
  constexpr int kLooks = 3;
  for (int i = 0; i < kLooks && !ran.failed; ++i) {
    ran.failed = !(point.*Of(LookTag()))(ctx, state, /*unproved=*/nullptr,
                                         /*most=*/1)
                      .ok();
  }
  if (ran.failed || point.*Of(PartTag()) != commit) return;
  TimePasses();
  point.*Of(PartTag()) = commit;
}

// The rest of a point on ext4. Nothing happens while there is no proof; then
// comes another request's change of another object, which gives one unless the
// commit had failed. `wait`: where the point is, said once more, so that crux
// need not follow it from anywhere else.
template <typename Part>
[[maybe_unused]] void RunToTheProof(Context &ctx, SyncPoint &point, Part wait,
                                    Ran &ran) {
  point.*Of(PartTag()) = wait;
  Step(ctx, point, ran);
  Check(!ran.ended && g_commit.there, "ended-without-a-proof");
  if (ran.failed || g_commit.failed_untold || !Either("a-later-change")) return;
  ++g_object.clock;
  ctx.dirty.proved_at = g_object.clock;
  g_commit.verdict = true;
  point.*Of(PartTag()) = wait;
  Step(ctx, point, ran);
  Check(ran.ended || ran.failed, "the-point-ends");
}

Ran Run(Context &ctx, SyncPoint &point) {
  Ran ran;
  using Part = std::remove_reference_t<decltype(point.*Of(PartTag()))>;
  if constexpr (BETWEEN) RunToTheCommit(ctx, point, Part::kCommit, ran);
  for (int i = 0; i < kMostSteps; ++i) Step(ctx, point, ran);
  bool waits = !ran.ended && !ran.failed;
  Check(!waits || (!TELLS && point.AwaitsProof()), "the-point-ends");
  if constexpr (!TELLS) {
    if (waits) RunToTheProof(ctx, point, Part::kProof, ran);
  }
  return ran;
}

// What the walk notes of a row that it leaves, `noted`, for the next point.
void CheckLeft(const SyncPoint &point, bool noted) {
  const DirtyRow &row = g_commit.row;
  bool own_fsync =
      S_ISREG(row.mode) && (row.needs == DirtyNeeds::kWritten || HOLDS_TIMES);
  const OldestDirty &there =
      own_fsync ? point.*Of(LeftWrittenTag()) : point.*Of(LeftOthersTag());
  const OldestDirty &other =
      own_fsync ? point.*Of(LeftOthersTag()) : point.*Of(LeftWrittenTag());
  uint64_t seq = noted ? row.seq : 0;
  bool atime = row.reason == DirtyReason::kAtime;
  Check(there.atime == (atime ? seq : 0) && there.mutation == (atime ? 0 : seq),
        "left-row-not-noted");
  Check(other.atime == 0 && other.mutation == 0, "noted-among-the-others");
}

void Prove() {
  AnyState();
  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  Storage<Context> ctx;
  new (&ctx.value)
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};
  ctx.value.filesystem.sync_scheme =
      TELLS ? SyncScheme::kOneCommit : SyncScheme::kOneCommitProvedLater;
  ctx.value.dirty.proved_at = Any64("proved-at");
  Assume(ctx.value.dirty.proved_at <= g_object.clock);

  DirtyBounds old = {.mutation = Any64("old"), .atime = Any64("old-atime")};
  const DirtyRow &row = g_commit.row;
  uint64_t bound = row.reason == DirtyReason::kAtime ? old.atime : old.mutation;
  bool due =
      row.needs != DirtyNeeds::kFailed && row.seq <= bound && !g_sync.kept;
  uint64_t changed_before = g_object.last_change;

  SyncPoint point(old);
  Ran ran = Run(ctx.value, point);

  Check(due || g_commit.commits == 0, "a-commit-with-nothing-due");
  Check(due || g_object.opens == 0, "touched-though-undue");
  bool young = row.needs != DirtyNeeds::kFailed && row.seq > bound;
  if (ran.ended) CheckLeft(point, young && !g_sync.kept);
  Check(point.cleared() == (g_commit.there ? 0 : 1), "count");
  bool changed = g_object.last_change != changed_before;
  bool failed = g_object.unopened || !point.object_failure().ok();
  if (S_ISREG(row.mode) && !g_object.unopened) {
    Check(g_object.error == 0 || g_object.marked || g_object.statement_failed,
          "failed-not-marked");
  }
  Check(!g_commit.there || !ran.ended || !due || changed || failed ||
            g_sync.pruned,
        "due-but-left");
#ifdef VACUITY_ACCEPT
  if (!g_commit.there) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  // The rarest: the commit had failed, and said nothing.
  if (g_commit.failed_untold && !ran.ended) Check(false, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
