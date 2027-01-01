// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rest of a start (dcfs/backing.cc:Startup, as it is, with OrderByPlace,
// ProbeRecoveredRows, RereadRecovered and what they call there), for crux-llvm,
// over StartRun as its own proof has it and the stubs of the metadata cache and
// of the backing filesystem (probe_stubs.cc).

// Proved, for two rows, whatever their handles answer and whatever fails:
// - a row goes only if its object has no link left, or its handle reaches
//   another; one whose handle answers ESTALE, or could not be asked, stays;
// - one whose object is found to be gone goes, unless its deletion fails;
// - once the start succeeds, whatever StartRun forgot of a row was asked for
//   again, or is known since a read after the start began; and so was a name
//   that it made unknown: with others if its directory's listing is complete,
//   or that could not be told, and else alone;
// - what a connection of an earlier run may have open is not read again by its
//   handle;
// - a directory is listed, or a name that the cache had in one that is not
//   listed is read, only once the directory is known to be outside every name
//   of dcfs.mountpoints, and not if that could not be told;
// - the errors that the directories may have had are recorded, if the last run
//   died on this boot, or the start fails;
// - StartRun knows whether the source is read-only;
// - a start that is owed nothing asks the backing filesystem for nothing here;
// - on NFS the run is noted before StartRun has the cache name this boot, and
//   the names that earlier runs left are found once the root is there and
//   before anything is read again; a start that fails at either does not go on.

// FIRST and SECOND say why each row is asked about and what its handle answers
// (the shape of the lists has to be fixed for crux). BUILD.bazel has the
// combinations that are proved: chosen ones, not all.

// Not covered: that a read records only what is current (RefreshAttrs and the
// others); more than two rows, or one name; the root's, which is not probed; a
// lost name in a directory that is listed again, that is below a name of
// dcfs.mountpoints or that is gone (RereadNames passes over those); what a
// lookup of a known name records of other rows; that no name is tried after one
// in a directory that cannot be opened; one that went before its probe; rows
// that a listing fills besides its own; the rows of dcfs.mountpoints' own names
// (NoteMountpoints); more than one order of the rows; a directory that changes
// while a lost name in it is resolved (ResolveNames' `changed`), whose answer
// is not recorded though RereadNamesOf counts the name as done: no request that
// changes one runs during a start; what each statement does, and each request
// to the backing filesystem; on NFS, more than one shape of the rows, and what
// a read makes of a link count there; and Abseil's own asserts, which these
// runs are built without.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "absl/random/random.h"
#include "absl/status/status.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/probe_ghost.h"

#if ON_NFS
#include <utility>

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

constexpr std::array<ProbeShape, kProbeRows> kShapes = {{FIRST, SECOND}};

constexpr bool IsOwedAnything() {
  return std::ranges::any_of(kShapes, [](const ProbeShape &shape) {
    return shape.owed != Owed::kNothing;
  });
}

constexpr bool HasADeadConnection() {
  return std::ranges::any_of(
      kShapes, [](const ProbeShape &shape) { return shape.dead_held; });
}

// As StartRun, or an earlier start, left it.
void AnyRow(const ProbeShape &shape, ProbeRow &row) {
  bool forgotten = IsMutated(shape.owed);
  row.attrs_known = shape.owed != Owed::kAccessed && !forgotten &&
                    !shape.dead_held && Either("attrs-known");
  row.xattrs_known = !forgotten && !shape.dead_held && Either("xattrs-known");
  row.listing_whole = false;
}

void CheckRow(const ProbeShape &shape, const ProbeAsked &asked,
              const ProbeRow &row) {
  if (!IsProbed(shape) || MayBeThere(shape)) return;
  Check(!row.there || asked.row_stuck, "row-left-of-a-gone-object");
}

// What is still unknown was asked for, if the object is there to ask.
void CheckReread(const ProbeShape &shape, const ProbeAsked &asked,
                 const ProbeRow &row) {
  if (!row.there || shape.dead_held) return;
  bool mutated = IsMutated(shape.owed) && asked.found;
  if (mutated || shape.owed == Owed::kAccessed) {
    Check(row.attrs_known || asked.attrs, "attributes-not-read-again");
  }
  if (!mutated) return;
  Check(row.xattrs_known || asked.xattrs, "xattrs-not-read-again");
  Check(!shape.known_name || asked.name || asked.below,
        "known-name-not-read-again");
  if (shape.owed != Owed::kListed) return;
  Check(asked.side, "side-not-asked");
  Check(asked.listing || asked.below, "listing-not-read");
}

void CheckStarted(const Context &ctx) {
  Check(!ctx.rereading, "rereading-left");
  Check(g_probe.directories_marked ||
            !(g_probe.last_run_died && g_probe.each_object),
        "directory-errors-forgotten");
  if (!IsOwedAnything()) {
    Check(!g_probe.backing_asked, "asked-though-nothing-owed");
    return;
  }
  for (size_t i = 0; i < kProbeRows; ++i) {
    CheckRow(kShapes[i], g_probe.asked[i], g_probe.db.rows[i]);
    CheckReread(kShapes[i], g_probe.asked[i], g_probe.db.rows[i]);
  }
  Check(!g_probe.db.lost_name || g_probe.names_unread, "name-not-read-again");
}

void Prove() {
  AssertMayWaitForDisk();
  Request state;
  g_probe.last_run_died = Either("died");
  g_probe.each_object = Either("each-object");
  g_probe.read_only = Either("read-only");
  for (size_t i = 0; i < kProbeRows; ++i) {
    AnyRow(kShapes[i], g_probe.db.rows[i]);
    g_probe.shapes[i] = kShapes[i];
  }
  g_probe.name = LostName::LOST_NAME;
  g_probe.db.lost_name = g_probe.name != LostName::kNone;
  g_probe.db.lost_name_listed = g_probe.db.lost_name && Either("name-listed");

  Storage<sqlite3::Connection> db;
  using Mounts = std::remove_reference_t<decltype(Context::mounts)>;
  Storage<Mounts> mounts;
  new (&mounts.value) Mounts();
  Storage<absl::BitGen> numbers;
  Storage<Context> ctx;
  new (Cleared(ctx.value))
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};

#if ON_NFS
  Storage<HiddenNameNotes> notes;
  Storage<SillyRenames> silly_renames;
  ctx.value.hidden_files.emplace(*Cleared(notes.value),
                                 "the-boot-that-the-notes-are-told-of",
                                 std::move(*Cleared(silly_renames.value)));
#endif

  constexpr uint64_t kMount = 5;
  absl::Status started = Startup(ctx.value, state, FileDescriptor(), "b",
                                 kMount, HasADeadConnection());

  if (started.ok()) CheckStarted(ctx.value);
  if (started.ok()) {
    Check(g_probe.run_noted == ON_NFS, "run-not-noted");
    Check(g_probe.names_found == ON_NFS, "names-not-found");
  }
#ifdef VACUITY_ACCEPT
  if (started.ok()) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (!started.ok() && g_probe.has_root) Check(false, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
