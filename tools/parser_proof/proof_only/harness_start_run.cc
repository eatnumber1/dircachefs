// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The recovery at a start (dcfs/backing.cc:StartRun, as it is, with AddHeld,
// CloseHolds, CloseWrittenHolds, LateClose and HowItEnded), for crux-llvm, over
// the stubs of the metadata cache and of the read by handle (start_stubs.cc).

// Proved, for two objects in any state that the last run may have left them in
// (CheckNothingOwedIsLost), however it ended, and whatever fails:
// - at each commit, so in whatever a crash of this start leaves, that is so
//   again: nothing that was owed is lost, and a start that fails has cleared
//   nothing;
// - once it succeeds nothing that is cached and known is other than what the
//   backing filesystem has;
// - each row that it made unknown is in the lists that it returns, for the
//   probe and the re-read, once, and none that it carries is;

// - no dirty row goes or gets a weaker reason, and one is carried only after a
//   clean stop, or if it was and the daemon died alone, on the same boot and
//   mount;
// - a hold ends, by its late close, unless a connection of an earlier run
//   lives: then each file that was open is held, unknown, dirty for a mutation
//   and in Context::dead_held;

// - after a death on this boot no row of a file that a write may have grown is
//   one that a sync can clear, those made by this start among them;
// - this boot and mount are named, and the clean shutdown ended, in one durable
//   commit, after every hold of another boot has ended and with its mounts.

// START says how the last run ended and FIRST and SECOND which rows it left
// (the shape of the lists has to be fixed for crux); BUILD.bazel has the
// combinations.

// Not covered: more than two objects, and more than one that is held where a
// connection of an earlier run lives (crux cannot follow absl's set when it
// grows); that the last run left nothing owed unsaid, which the proofs of the
// requests and of the stop have to show; what each statement does (the stubs
// say it by hand); and, which the stubs leave out, the failures that
// ReviseNeeds finds were not told and RowsToRecover::listed.

#include <algorithm>
#include <array>
#include <cstddef>
#include <type_traits>
#include <vector>

#include "absl/random/random.h"
#include "absl/status/statusor.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/sqlite.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/start_ghost.h"

namespace dcfs {
namespace {

// A T that is never constructed, for a reference that nothing looks behind, or
// never destroyed, for one whose destructor is no part of the proof.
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

enum class Start {
  kTrusted,   // after a clean stop, on the same boot and mount
  kDied,      // the daemon alone died
  kRebooted,  // on another boot
  kAnother,   // on another mount of the source, or of a fresh database
  kDead,      // a connection of an earlier run lives, on any mount
};
// The dirty row of an object: none, one that is a mutation's or not, or one of
// either that a death of the daemon alone leaves carried.
enum class Dirt { kNone, kOther, kMutation, kCarried };
struct Shape {
  Dirt dirt;
  bool held;
  bool regular;
};

constexpr Start kStart = Start::START;
constexpr std::array<Shape, kStartRows> kShapes = {{FIRST, SECOND}};

void AnyRow(const Shape &shape, StartRow &row) {
  row.known = Either("known");
  row.fresh = Either("fresh");
  row.rest_old = Either("rest-old");
  row.capability_old = Either("capability-old");
  row.dirty = shape.dirt != Dirt::kNone;
  // Where the start may carry none, any may have been until then.
  row.carried = shape.dirt == Dirt::kCarried ||
                (kStart != Start::kDied && Either("carried"));
  row.mutation = shape.dirt == Dirt::kMutation ||
                 (shape.dirt == Dirt::kCarried && Either("mutation"));
  row.store = !row.mutation && Either("store");
  row.grown = Either("grown");
  row.lost = !row.grown && Either("lost");
  row.held = shape.held;
  row.written = Either("written");
  row.copied = Either("copied");
}

void AnyObject(const Shape &shape, StartObject &object) {
  object.as_copied = Either("as-copied");
  object.read_since = Either("read-since");
  object.stored_since = Either("stored-since");
  object.links = Any32("links");
  object.times_are_times = Either("times");
  object.fill_allowed = Either("fill-allowed");
  object.regular = shape.regular;
  object.unnamed = Either("unnamed");
  // A power cut has undone what it could.
  Assume(!Rebooted() || (!object.read_since && !object.stored_since));
}

void AnyLastRun(StartDatabase &db) {
  db.held_mount = true;
  db.boot = db.mount = LastSeen::kThis;
  db.clean = Either("clean");
  if (kStart == Start::kTrusted) db.clean = true;
  if (kStart == Start::kDied) db.clean = false;
  if (kStart == Start::kRebooted) {
    // The kernel counts the mounts anew at each boot.
    db.boot = LastSeen::kAnother;
    if (Either("another-mount-too")) db.mount = LastSeen::kAnother;
  }
  if (kStart == Start::kAnother) {
    db.mount = LastSeen::kAnother;
    if (Either("fresh")) db.boot = db.mount = LastSeen::kNone;
  }
  if (kStart == Start::kDead && Either("mounted-anew")) {
    db.mount = LastSeen::kAnother;
  }
}

bool Lists(const std::vector<InodeId> &ids, InodeId id) {
  return std::ranges::count(ids, id) == 1;
}

// What this start gives back of a row that was `before`.
void CheckTheLists(const RowsToRecover &rows, InodeId id,
                   const StartRow &before) {
  bool recovers = kStart != Start::kTrusted;
  bool spared = kStart == Start::kDied && before.carried;
  bool forgets = recovers && before.dirty && !spared;
  bool mutated = forgets && before.mutation;
  bool accessed = !mutated && (forgets || (recovers && before.held));
  Check(Lists(rows.mutated, id) == mutated, "list-of-the-mutated");
  Check(Lists(rows.accessed, id) == accessed, "list-of-the-accessed");
}

void CheckTheDirtyRow(const StartRow &before, const StartRow &row,
                      bool started) {
  if (!before.dirty) return;
  Check(row.dirty, "dirty-row-gone");
  Check(row.mutation || !before.mutation, "mutation-forgotten");
  Check(row.mutation || row.store || !before.store, "store-forgotten");
  if (!row.carried || kStart == Start::kTrusted) return;
  Check(before.carried, "carried-though-changed");
  // A start that failed may have left it as it was.
  Check(!started || kStart == Start::kDied, "carried-across-more-than-a-death");
}

void CheckStarted(const Context &ctx, InodeId id, const StartRow &before,
                  const StartRow &row, const StartObject &object) {
  if (!row.there) return;
  if (!before.dirty && !before.held && !g_start.failed) {
    Check(row.known == before.known, "bystander-forgotten");
  }
  Check(!row.known || row.fresh, "old-attributes-served");
  Check(!row.rest_old && !row.capability_old, "old-rest-served");
  if (kStart == Start::kDead) {
    bool open = before.held || (before.mutation && object.regular);
    Check(row.held == open, "held-for-the-dead");
    Check(!open || (!row.known && row.dirty && row.mutation && !row.carried),
          "dead-open-not-marked");
    Check(ctx.dead_held.contains(id) == open, "dead-held");
  } else {
    Check(!row.held, "hold-left");
    Check(!ctx.dead_held.contains(id), "dead-held");
  }
  bool died = kStart != Start::kRebooted && !g_start.clean_before;
  if (died) Check(!row.dirty || !row.grown, "write-error-forgotten");
}

// What a start that succeeds leaves, and gives back.
void CheckTheStart(const Context &ctx, const RowsToRecover &rows,
                   const StartDatabase &before) {
  Check(!g_start.db.clean, "clean-while-running");
  Check(g_start.db.boot == LastSeen::kThis, "boot-not-named");
  Check(g_start.db.mount == LastSeen::kThis, "mount-not-named");
  Check(g_start.durable, "start-not-durable");
  Check(g_start.db.held_mount == (kStart != Start::kRebooted), "held-mount");
  Check(rows.unclean == !before.clean, "unclean");
  Check(rows.last_run_died == (!before.clean && kStart != Start::kRebooted),
        "last-run-died");
  for (size_t i = 0; i < kStartRows; ++i) {
    CheckTheLists(rows, kStartIds[i], before.rows[i]);
    CheckStarted(ctx, kStartIds[i], before.rows[i], g_start.db.rows[i],
                 g_start.objects[i]);
  }
}

void Prove() {
  AnyLastRun(g_start.db);
  for (size_t i = 0; i < kStartRows; ++i) {
    AnyRow(kShapes[i], g_start.db.rows[i]);
    AnyObject(kShapes[i], g_start.objects[i]);
  }
  AssumeNothingOwedIsLost();
  StartDatabase before = g_start.db;
  g_start.clean_before = before.clean;

  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  Storage<Context> ctx;
  new (&ctx.value)
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};

  constexpr char kBoot[] = {kThisBoot};
  // One that seems to live after a reboot is another mount's.
  bool lives = kStart == Start::kDead ||
               (kStart == Start::kRebooted && Either("seems-to-live"));
  absl::StatusOr<RowsToRecover> rows =
      StartRun(ctx.value, {kBoot, 1}, kThisMount, lives);

  Check(g_start.transactions == 0, "transaction-left-open");
  CheckNothingOwedIsLost();
  for (size_t i = 0; i < kStartRows; ++i) {
    CheckTheDirtyRow(before.rows[i], g_start.db.rows[i], rows.ok());
  }
  if (rows.ok()) CheckTheStart(ctx.value, *rows, before);
#ifdef VACUITY_ACCEPT
  if (rows.ok()) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  // As late as it can be.
  if (!rows.ok() && !g_start.db.clean && g_start.db.boot == LastSeen::kThis) {
    Check(false, "vacuity-refuse");
  }
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
