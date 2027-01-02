// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How a start on NFS finds the names that earlier runs left
// (dcfs/backing.cc:FindNamesOfEarlierRuns, as it is, with
// ReturnNameTakenBefore, NotedDirectoryRow, HiddenNamesIn, ListForNamesOfClient
// and what they call there), for crux-llvm, over the stubs of the NFS server,
// of the notes and of the metadata cache (earlier_names_stubs.cc).

// Proved, for two directories, each removed or not, whatever the client still
// believes of them and whatever fails:
// - a name that an earlier run took from its file is settled before anything
//   else, and its note goes unsettled only if its directory was removed;
// - each noted directory is read once and to its end, after the client was made
//   to ask the server again;
// - once the start succeeds, each hidden name in one that is there is known
//   and marked, and is kept for the programs of an earlier run if a run of this
//   boot noted the directory, and only then;
// - a note goes if its directory was removed or has no hidden name, and else
//   never, also in a start that fails;

// - after a run on this boot each directory with a mutation's mark is suspect,
//   before it is listed; it is listed to the end, each name in it that may be
//   the NFS client's is asked for, and no other is; and it stays suspect,
//   unless it was removed. After a run on another boot none of that is;
// - a start refuses only if something failed.

// NOTES are the notes, HAS what each directory has beside a program's file,
// DIRTY the directories with a mark, and TAKEN whether a name was taken (the
// lengths of the lists have to be fixed for crux); BUILD.bazel has the
// combinations.

// Not covered: two noted directories in one run (crux cannot follow a table of
// absl's with two entries); more notes than two, or parts of a listing than
// one; errors of the backing filesystem but ENOENT, ESTALE, EACCES and EIO, and
// of the database but EIO; what makes a name a hidden one
// (harness_hidden_names.cc), and what HiddenFiles does with it
// (harness_hidden_files.cc); and the statements of the notes.

// Nor that a population ends a suspicion only if it showed no name of the
// client's, and that a directory that stays suspect is asked again
// (dir_cache_fs_hidden_names_test.cc: AListingThatMeetsTheClientsName...,
// ANameOfTheNfsClientsIsAskedForEachTime); a directory that is removed between
// two of the start's calls; and Abseil's own asserts, which these runs are
// built without.

#include <algorithm>
#include <array>
#include <cstddef>
#include <utility>

#include "absl/status/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/hidden_files.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/silly_renames.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/earlier_names_ghost.h"
#include "tools/parser_proof/xattr_context.h"

namespace dcfs {
namespace {

constexpr std::array<EarlierNote, NOTE_COUNT> kNotes = {NOTES};
constexpr std::array<EarlierDirty, DIRTY_COUNT> kDirty = {DIRTY};
constexpr std::array<Has, kEarlierDirectories> kHas = {HAS};

constexpr bool IsNoted(size_t place) {
  return std::ranges::any_of(kNotes, [place](const EarlierNote &note) {
    return note.directory == place;
  });
}
constexpr bool IsNotedOnThisBoot(size_t place) {
  return std::ranges::any_of(kNotes, [place](const EarlierNote &note) {
    return note.directory == place && note.this_boot;
  });
}
constexpr bool IsMutated(size_t place) {
  return std::ranges::any_of(kDirty, [place](const EarlierDirty &dirty) {
    return dirty.directory == place && dirty.reason == DirtyReason::kMutation;
  });
}

void CheckTheNotes(size_t place, const EarlierDirectory &directory) {
  if (!IsNoted(place)) return;
  bool is_left = !directory.gone && kHas[place] == Has::kHidden;
  Check(directory.noted == is_left, "note");
  if (is_left) Check(directory.known, "hidden-name-not-found");
  Check(directory.marked == directory.known, "found-name-not-marked");
  Check(directory.prior == (is_left && IsNotedOnThisBoot(place)),
        "kept-for-another-boot");
}

void CheckTheClientsNames(size_t place, const EarlierDirectory &directory) {
  if (!g_earlier.on_this_boot || !IsMutated(place)) {
    Check(directory.populations == 0 && !directory.suspect,
          "listed-for-nothing");
    return;
  }
  if (directory.gone) return;
  Check(directory.suspect, "not-suspect");
  Check(directory.whole, "not-listed-to-the-end");
  Check(directory.clients_asked, "clients-name-not-asked-for");
}

// Not on the stack, whose memory holds any bytes (ANY_STACK_REWRITE): crux
// takes long over so many.
[[clang::no_destroy]] Storage<XattrContext> g_context;

void Prove() {
  AssertMayWaitForDisk();
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
  // It matters only to the search of the dirty directories.
  g_earlier.on_this_boot = true;
  if constexpr (!kDirty.empty()) {
    g_earlier.on_this_boot = Either("on-this-boot");
  }
  g_earlier.taken = TAKEN;
  g_earlier.unreadable = UNREADABLE;
  g_earlier.notes = kNotes;
  g_earlier.dirty = kDirty;
  for (size_t i = 0; i < kEarlierDirectories; ++i) {
    EarlierDirectory &directory = g_earlier.directories[i];
    directory.has = kHas[i];
    directory.noted = IsNoted(i);
    directory.gone = Either("gone");
  }

  XattrContext &ctx = *new (&g_context.value) XattrContext;
  // (BackingFilesystemFor, of NFS.)
  ctx.get().filesystem.has_casefold_directories = false;
  Storage<HiddenNameNotes> notes;
  Storage<SillyRenames> silly_renames;
  HiddenFiles &hidden_files =
      ctx.get().hidden_files.emplace(*Cleared(notes.value), kThisBoot,
                                     std::move(*Cleared(silly_renames.value)));
  Assume(hidden_files.BeginRun().ok());

  absl::Status found =
      FindNamesOfEarlierRuns(ctx.get(), state, hidden_files, kThisBoot);

  Check(found.ok() == !g_earlier.failed, "answer");
  if (found.ok()) {
    Check(!g_earlier.taken || g_earlier.settled, "name-left-taken");
    for (size_t i = 0; i < kEarlierDirectories; ++i) {
      CheckTheNotes(i, g_earlier.directories[i]);
      CheckTheClientsNames(i, g_earlier.directories[i]);
    }
  }
#ifdef VACUITY_ACCEPT
  Check(!found.ok(), "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(found.ok(), "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
