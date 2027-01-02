// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The recovery at a start (dcfs/backing.cc:StartRun, as it is, with AddHeld,
// CloseHolds, CloseWrittenHolds, LateClose and HowItEnded), for crux-llvm, over
// the stubs of the metadata cache and of the read by handle (start_stubs.cc)
// and StrCat as it is (start_text_stubs.cc).

// Proved, for two objects in any state that the last run may have left them in
// (CheckNothingOwedIsLost), however it ended, and whatever fails:
// - at each commit, so in whatever a crash of this start leaves, that is so
//   again: nothing that was owed is lost, and a start that fails has cleared
//   nothing;
// - once it succeeds nothing that is cached and known is other than what the
//   backing filesystem has;
// - each row that the recovery made unknown, and each that was held when it
//   ran, is in the lists that it returns, for the probe and the re-read, once,
//   and none that it carries is;
// - the names that the recovery makes unknown are read before it, for what it
//   is told of an earlier run's connection, and are in what it returns; none
//   is after a start that recovers nothing;

// - no dirty row goes or gets a weaker reason, and one is carried only after a
//   clean stop, or if it was and the daemon died alone, on the same boot and
//   mount;
// - a hold ends, by its late close, unless a connection of an earlier run
//   lives: then each file that was open is held, unknown, dirty for a mutation
//   and in Context::dead_held;

// - after a death on this boot no row of a file that a write may have grown is
//   one that a sync can clear, those made by this start among them;
// - this boot and mount are named, and the clean shutdown ended, in one durable
//   commit, after every hold of another boot has ended and with its mounts;
// - a start refuses only if a call failed.

// And of the names of dcfs.mountpoints and of removed files:
// - what the cached names do not show to be outside the names of the last start
//   and of this one is forgotten, before the recovery forgets the names that
//   tell it, if this start has a new one, has to recover a mutation's row or
//   finds a cache of v0.3.0; then the source is synced first, or, if it is
//   read-only, that counts as a name taken out;
// - the record for the next start has this one's names, and whether one was
//   taken out on this boot, in the same commit as the boot;
// - if the record does not vouch that the last start's mount of the source
//   mapped ids as this one's, every owner is forgotten, with that record, and
//   otherwise none is; this start's is recorded with the boot;
// - on another boot or mount no row goes because it says that its file has no
//   link: it is asked again, since the removal may be undone.

// And of the cache's mark (dcfs/cache_mark.h), there or not: without it the
// attributes of every regular file are forgotten and the source's sync is owed,
// in one commit, and while a connection of an earlier run lives no file's
// attributes are trusted (Context::files_unseen). With it nothing of that is.

// And of a cache that no boot but the one it was made on has used
// (cache_state.made_on_boot), which may have cached a change that the disk
// never got, with no row that says so: on another boot or mount all that it
// says is forgotten, before the doubt ends, whatever fails; the doubt ends on
// another boot, and there alone; a start that finds the sync owed begins it;
// and a cache that is not in doubt forgets nothing for it.

// And on NFS (dcfs/hidden_files.h, LateObject): what the last run was changing
// when it was killed on this boot, each row that the recovery is to find with a
// mutation's mark, is noted before the recovery, and no other row is; nothing
// is after a stop or a boot; and the rows of all that are noted are found,
// before a late close can record anything of one.

// START says how the last run ended, FIRST and SECOND which rows it left, NAMES
// which names there are and IDS how ids are mapped (the shape of the lists has
// to be fixed for crux); BUILD.bazel has the combinations.

// Not covered: more than two objects, and more than one that is held where a
// connection of an earlier run lives (crux cannot follow absl's set when it
// grows); that the last run left nothing owed unsaid, which the proofs of the
// requests and of the stop have to show; what each statement does (the stubs
// say it by hand), which names the recovery makes unknown among them; and,
// which the stubs leave out, the failures that ReviseNeeds finds were not told
// and RowsToRecover::listed.

// Nor, of the names: more than one, one that is a subvolume's, more than the
// first object below one, an update with no row below the root, and a record
// that is damaged. Of removed files: a row with no link that still has a name.
// And Abseil's own asserts, which these runs are built without.

#include <algorithm>
#include <array>
#include <cstddef>
#include <type_traits>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/random/random.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "dcfs/backing.h"
#include "dcfs/cache_mark.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_fds.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/start_ghost.h"

#if ON_NFS
#include "dcfs/hidden_files.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/silly_renames.h"
#endif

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
  row.ids_old = Either("ids-old");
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
  row.unnamed = Either("unnamed");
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
  // A power cut has undone what it could.
  Assume(!Rebooted() || (!object.read_since && !object.stored_since));
}

void AnyLastRun(StartDatabase &db) {
  db.held_mount = true;
  db.boot = db.mount = LastSeen::kThis;
  db.clean = Either("clean");
  db.unnamed_rows = Either("unnamed-rows");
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

// Whether nothing makes the start doubt a row that was `before`.
bool IsBystander(const StartRow &before, const StartObject &object) {
  // Another instance may have brought a removed file's link back.
  bool doubted = before.unnamed && !g_start.same_instance_before;
  bool unrecorded = !g_start.mark_there && object.regular;
  return !before.dirty && !before.held && !doubted && !unrecorded &&
         !g_start.failed && !g_start.ids_forgotten && !g_start.doubted_before;
}

void CheckStarted(const Context &ctx, InodeId id, const StartRow &before,
                  const StartRow &row, const StartObject &object) {
  if (!row.there) return;
  if (IsBystander(before, object)) {
    Check(row.known == before.known, "bystander-forgotten");
  }
  Check(!row.known || row.fresh, "old-attributes-served");
  Check(!row.ids_old, "old-ids-served");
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

// What it does for the names of dcfs.mountpoints.
void CheckTheNames(const Context &ctx) {
  Names names = g_start.names;
  bool has_one = names == Names::kSame || names == Names::kTakenOut;
  // (None of the names' runs has a row that is carried across a death.)
  bool doubts = kShapes[0].dirt == Dirt::kMutation && kStart != Start::kTrusted;
  bool forgets = names == Names::kAdded || names == Names::kUnguarded ||
                 names == Names::kOld || (has_one && doubts);
  Check(g_start.sides_forgotten == forgets, "sides-forgotten");
  bool taken_out = names == Names::kTakenOut || names == Names::kOld ||
                   (names == Names::kUnguarded && g_start.read_only) ||
                   (names == Names::kTaken && kStart != Start::kRebooted);
  Check(ctx.mountpoints.taken_out == taken_out, "taken-out-not-noted");
  Check(g_start.db.names_recorded, "names-not-recorded");
}

// What a start that succeeds leaves, and gives back.
void CheckTheStart(const Context &ctx, const RowsToRecover &rows,
                   const StartDatabase &before) {
  Check(!g_start.db.clean, "clean-while-running");
  Check(g_start.db.boot == LastSeen::kThis, "boot-not-named");
  Check(g_start.db.mount == LastSeen::kThis, "mount-not-named");
  Check(g_start.durable, "start-not-durable");
  Check(g_start.db.held_mount == (kStart != Start::kRebooted), "held-mount");
  CheckTheNames(ctx);
  bool recovers = kStart != Start::kTrusted;
  Check(rows.names.size() == (recovers ? 1 : 0), "lost-names-not-given-back");
  if (recovers && rows.names.size() == 1) {
    const auto &[dir, names] = *rows.names.begin();
    Check(dir == kLostNameIn && names.size() == 1 && names[0].size() == 1 &&
              names[0][0] == kLostName,
          "another-lost-name");
  }
  // A database that no run has used has nothing to forget.
  Check(g_start.ids_forgotten ==
            (before.boot != LastSeen::kNone && !g_start.ids_vouched_before),
        "ids-forgotten");
  Check(g_start.db.ids == IdsRecord::kThis, "ids-not-recorded");
  Check(ctx.unnamed_rows == before.unnamed_rows, "unnamed-rows-forgotten");
  bool mark_gone = !g_start.mark_there;
  Check(g_start.files_forgotten == mark_gone, "files-forgotten");
  Check(g_start.db.sync_owed == (before.sync_owed || mark_gone),
        "sync-not-owed");
  Check(g_start.db.made_on_boot ==
            (before.sync_owed ||
             (before.made_on_boot && kStart != Start::kRebooted)),
        "doubt-of-a-fresh-cache");
  Check(ctx.files_unseen == (mark_gone && kStart == Start::kDead),
        "files-unseen");
  Check(rows.last_run_died == (!before.clean && kStart != Start::kRebooted),
        "last-run-died");
  Check(g_start.late_rows_found == ON_NFS, "late-rows-not-found");
  Check(g_start.late_noted == (ON_NFS && rows.last_run_died),
        "late-objects-not-noted");
  for (size_t i = 0; i < kStartRows; ++i) {
    Check(g_start.noted_late[i] ==
              (g_start.late_noted &&
               absl::c_linear_search(rows.mutated, kStartIds[i])),
          "another-late-object");
    CheckTheLists(rows, kStartIds[i], before.rows[i]);
    CheckStarted(ctx, kStartIds[i], before.rows[i], g_start.db.rows[i],
                 g_start.objects[i]);
  }
}

void CheckEnds([[maybe_unused]] bool is_ok) {
#ifdef VACUITY_ACCEPT
  if (is_ok) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  // As late as it can be.
  if (!is_ok && !g_start.db.clean && g_start.db.boot == LastSeen::kThis) {
    Check(false, "vacuity-refuse");
  }
#endif
}

void Prove() {
  AssertMayWaitForDisk();
  Request state;
  AnyLastRun(g_start.db);
  for (size_t i = 0; i < kStartRows; ++i) {
    AnyRow(kShapes[i], g_start.db.rows[i]);
    AnyObject(kShapes[i], g_start.objects[i]);
    // A database that no run has used has the row of no removed file,
    // nor anything that a mount showed.
    const StartRow &row = g_start.db.rows[i];
    Assume(g_start.db.boot != LastSeen::kNone ||
           (!row.unnamed && !row.ids_old));
  }
  g_start.ids = Ids::IDS;
  if (g_start.ids == Ids::kUnrecorded || g_start.db.boot == LastSeen::kNone) {
    g_start.db.ids = IdsRecord::kNone;
  }
  if (g_start.ids == Ids::kOther || g_start.ids == Ids::kOtherMap) {
    g_start.db.ids = IdsRecord::kAnother;
  }
  g_start.mark_there = Either("mark-there");
  g_start.db.sync_owed = Either("sync-owed");
  g_start.db.made_on_boot = Either("made-on-boot");
  AssumeNothingOwedIsLost();
  g_start.names = Names::NAMES;
  g_start.read_only = Either("read-only");
  // The first alone may be below a name.
  g_start.objects[0].shown_outside = false;
  StartDatabase before = g_start.db;
  g_start.clean_before = before.clean;
  g_start.rebooted_before = Rebooted();
  g_start.same_instance_before = IsSameInstance();
  g_start.doubted_before = before.made_on_boot && !g_start.same_instance_before;
  g_start.ids_vouched_before = AreIdsVouchedFor();

  Storage<sqlite3::Connection> db;
  using Mounts = std::remove_reference_t<decltype(Context::mounts)>;
  Storage<Mounts> mounts;
  new (&mounts.value) Mounts();
  mounts.value.SetNoAtime(FileDescriptor(), SourceIdMap(MappingOfThis()));
  Storage<absl::BitGen> numbers;
  Storage<Context> ctx;
  new (Cleared(ctx.value))
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};

  // Only IsThere is called of it, a stub.
  Storage<CacheMark> mark;
  ctx.value.mark = &mark.value;
  ctx.value.source_read_only_at_start = g_start.read_only;
  ctx.value.overflow_ids = {.uid = kUnmappedUid, .gid = kUnmappedGid};
  if (g_start.names == Names::kSame || g_start.names == Names::kAdded) {
    ctx.value.mountpoints.names.emplace(1, kName);
  }

#if ON_NFS
  Storage<HiddenNameNotes> notes;
  Storage<SillyRenames> silly_renames;
  ctx.value.hidden_files.emplace(*Cleared(notes.value),
                                 "the-boot-that-the-notes-are-told-of",
                                 std::move(*Cleared(silly_renames.value)));
#endif

  constexpr char kBoot[] = {kThisBoot};
  // One that seems to live after a reboot is another mount's.
  bool lives = kStart == Start::kDead ||
               (kStart == Start::kRebooted && Either("seems-to-live"));
  absl::StatusOr<RowsToRecover> rows =
      StartRun(ctx.value, state, {kBoot, 1}, kThisMount, lives);

  CheckNothingOwedIsLost();
  for (size_t i = 0; i < kStartRows; ++i) {
    CheckTheDirtyRow(before.rows[i], g_start.db.rows[i], rows.ok());
  }
  Check(rows.ok() || g_start.failed, "refused-though-nothing-failed");
  if (rows.ok()) CheckTheStart(ctx.value, *rows, before);
  CheckEnds(rows.ok());
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
