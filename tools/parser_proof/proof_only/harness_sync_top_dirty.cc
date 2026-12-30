// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which directory a sync point syncs first for the sake of one
// (dcfs/sync_point.cc:TopDirty, as it is, with Above, NameDurable and
// NoteFailure), for crux-llvm, over the stubs of the database's and the backing
// filesystem's answers (sync_walk_stubs.cc).

// Proved, for one to three directories, each held by the next, and the last by
// the root or, in a damaged cache, by any of them; for any rows, seqs and
// changes of theirs, any of them tried in vain before, and any failure: the
// climb ends. The directory it names is the one asked about or above it, has a
// durable name, so that its fsync covers all that its row stands for, and is
// old enough, not failed and not tried in vain; each one passed on the way has
// a name that waits for the one above. It names none only where one on the way
// was tried in vain, is too young or failed, cannot be asked for, or is met
// again; why it cannot be asked for is told, unless the directory is gone.

// Not covered: that the row asked about is due, which the caller has asked, and
// a longer way up.
#include <sys/stat.h>

#include <array>
#include <cstddef>
#include <optional>
#include <type_traits>

#include "absl/random/random.h"
#include "absl/status/statusor.h"
#include "bedrock/sqlite.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/sync_point.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/sync_walk_ghost.h"

namespace dcfs {
namespace {

// The private members of SyncPoint: an explicit instantiation may name them
// ([temp.spec.general]/6), and its friend hands them out.
template <typename Tag, auto member>
struct Exposed {
  friend constexpr auto Of(Tag) { return member; }
};
struct TopDirtyTag {};
constexpr auto Of(TopDirtyTag);
template struct Exposed<TopDirtyTag, &SyncPoint::TopDirty>;
struct BeganTag {};
constexpr auto Of(BeganTag);
template struct Exposed<BeganTag, &SyncPoint::began_>;
struct TriedTag {};
constexpr auto Of(TriedTag);
template struct Exposed<TriedTag, &SyncPoint::tried_>;
struct AskedTag {};
constexpr auto Of(AskedTag);
template struct Exposed<AskedTag, &SyncPoint::asked_backing_>;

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

// The ids, the root's first. Their order says nothing to a climb.
constexpr std::array<InodeId, kDirectories> kIds = {kRootInode, 5, 4, 3};

// The directory that the last climb named, or 0. Only the vacuity proofs read
// it.
[[maybe_unused]] InodeId g_named = 0;

// Directory 1 is asked about; i is held by i + 1, and the last, `length`, by
// directory `last_above`.
struct Shape {
  size_t length = 0;
  size_t last_above = 0;
  Asks failing = Asks::kNone;
  InodeId failing_for = 0;
};

void MakeDirectories(const Shape &shape) {
  g_walk = {};
  g_named = 0;
  g_walk.began = {.fills = {.seq = Any64("fills")}, .seq = Any64("clock")};
  g_walk.failing = shape.failing;
  g_walk.failing_for = shape.failing_for;
  g_walk.pruned = Either("pruned");
  for (size_t i = 0; i < kDirectories; ++i) {
    GhostDirectory &directory = g_walk.directories[i];
    directory = {.id = kIds[i],
                 .above = kIds[i < shape.length ? i + 1 : shape.last_above],
                 .above_cached = Either("above-cached"),
                 .row = i == 1 || Either("row"),
                 .failed = i != 1 && Either("failed"),
                 .seq = Any64("seq"),
                 .changed = Either("changed"),
                 .tried = Either("tried")};
    Assume(directory.seq != 0 && directory.seq != kFailedDirectory);
  }
  g_walk.directories[0].above = kRootInode;
}

// What the climb says of the way that is truly there.
void CheckTop(const Shape &shape, const DirtyBounds &old, const DirtyRow &top) {
  bool reached = false;
  for (size_t i = 1; i <= shape.length; ++i) {
    const GhostDirectory &directory = g_walk.directories[i];
    if (reached) continue;
    reached = directory.id == top.id;
    Check(!directory.tried, "tried-in-vain");
    if (!reached) {
      Check(!IsNameDurable(directory), "passed-though-durable");
      continue;
    }
    Check(IsNameDurable(directory), "top-name-not-durable");
    Check(directory.row && !directory.failed && top.seq == directory.seq,
          "top-row");
    Check(i == 1 || directory.seq <= old.mutation, "top-too-young");
  }
  // The root, whose name needs nothing.
  if (!reached) {
    const GhostDirectory &root = g_walk.directories[0];
    Check(top.id == kRootInode && shape.last_above == 0, "top-not-on-the-way");
    Check(!root.tried, "tried-in-vain");
    Check(root.row && !root.failed && top.seq == root.seq, "top-row");
    Check(root.seq <= old.mutation, "top-too-young");
  }
  Check(S_ISDIR(top.mode), "top-mode");
  g_named = top.id;
}

// Whether the one asked about has to wait: on the way up from it, no further
// than to the first whose name the point knows to be durable, is one that the
// climb cannot pass, or the way comes back to one that it has passed.
bool SomeWait(const Shape &shape, const DirtyBounds &old) {
  bool waits = g_walk.directories[1].tried;
  bool ended = waits;
  for (size_t i = 1; i <= shape.length; ++i) {
    const GhostDirectory &directory = g_walk.directories[i];
    GhostDirectory above = Directory(directory.above);
    // With no row above, nobody asks the guards.
    bool known_durable =
        !above.row || (IsNameDurable(directory) && !g_walk.pruned);
    bool stops = above.tried || above.failed || above.seq > old.mutation;
    waits = waits || (!ended && !known_durable && stops);
    ended = ended || known_durable || stops;
  }
  return waits || (!ended && shape.last_above != 0);
}

void CheckNone(const Shape &shape, const DirtyBounds &old,
               const SyncPoint &point) {
  bool told_gone = !point.may_be_gone().empty();
  bool told = !point.object_failure().ok();
  if (g_walk.unreached == 0) {
    Check(SomeWait(shape, old), "none-though-one-is-due");
    Check(!told && !told_gone, "a-failure-made-up");
    return;
  }
  Check(told_gone == g_walk.may_be_gone, "may-be-gone");
  Check(told == (!g_walk.gone && !g_walk.may_be_gone), "failure-not-told");
}

void ProveShape(Context &ctx, const Shape &shape) {
  Request state;
  MakeDirectories(shape);
  DirtyBounds old = {.mutation = Any64("old"), .atime = Any64("old-atime")};
  // The bounds are of rows that were there when the point was made (OldEnough).
  Assume(old.mutation <= g_walk.began.seq);
  Assume(g_walk.began.seq < kFailedDirectory);
  SyncPoint point(old);
  point.*Of(BeganTag()) = g_walk.began;
  g_walk.tried = &(point.*Of(TriedTag()));
  const GhostDirectory &asked = g_walk.directories[1];
  DirtyRow row = {.id = asked.id, .mode = S_IFDIR, .seq = asked.seq};

  absl::StatusOr<std::optional<DirtyRow>> top =
      (point.*Of(TopDirtyTag()))(ctx, state, row);

  Check(top.ok() == !g_walk.statement_failed, "statement-failure");
  Check(point.*Of(AskedTag()) == g_walk.asked_backing, "asked-not-noted");
  if (top.ok() && top->has_value()) CheckTop(shape, old, **top);
  if (top.ok() && !top->has_value()) CheckNone(shape, old, point);
#ifdef VACUITY_ACCEPT
  // (Not from `top` itself: crux reads what a guard on the same line would keep
  // from it.)
  // The last on the way is never named if it is held by itself or by another
  // that was passed: that one has a row, which is old.
  constexpr size_t kLastNamed = LAST_ABOVE > 1 ? LENGTH - 1 : LENGTH;
  if (g_named == kIds[kLastNamed]) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (top.ok() && !top->has_value() && g_walk.unreached == kIds[LENGTH]) {
    Check(false, "vacuity-refuse");
  }
#endif
}

void Prove() {
  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  Storage<Context> ctx;
  new (&ctx.value)
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};
  constexpr size_t kLength = LENGTH;
  Shape shape = {.length = kLength, .last_above = LAST_ABOVE};
  ProveShape(ctx.value, shape);
  for (size_t i = 1; i <= kLength; ++i) {
    shape.failing_for = kIds[i];
    shape.failing = Asks::kCachedParent;
    ProveShape(ctx.value, shape);
    shape.failing = Asks::kParent;
    ProveShape(ctx.value, shape);
  }
  shape.failing = Asks::kDirtySince;
  for (InodeId id : kIds) {
    shape.failing_for = id;
    ProveShape(ctx.value, shape);
  }
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
