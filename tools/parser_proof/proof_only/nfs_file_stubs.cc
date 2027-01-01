// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proofs of an open, a close, a last FORGET and a stop
// on NFS (harness_open_file.cc, and harness_release_file.cc, harness_forget.cc
// and harness_stop.cc with NFS), beside open_stubs.cc: what dcfs does with the
// hidden names of a file, as hidden_change_of_a_file and hidden_change_leave
// show it, and what it remembers of them (hidden_memory_*).
#include <cstdint>
#include <utility>

#include "absl/base/nullability.h"
#include "dcfs/context.h"
#include "dcfs/hidden_files.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/silly_renames.h"
#include "tools/parser_proof/cache_invariant.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/nfs_file_ghost.h"
#include "tools/parser_proof/open_file_state.h"
#include "tools/parser_proof/open_ghost.h"

namespace dcfs {

NfsFileGhost g_nfs_file;

void PutHiddenFiles(Context &ctx) {
  Storage<HiddenNameNotes> notes;
  Storage<SillyRenames> silly_renames;
  ctx.hidden_files.emplace(*Cleared(notes.value), "",
                           std::move(*Cleared(silly_renames.value)));
  g_open.on_nfs = true;
  g_open.suspect = Either("suspect");
}

// NOLINTBEGIN(readability-convert-member-functions-to-static): the class is
// dcfs's own, whose members these are.
void HiddenFiles::Forgotten(int64_t id) {
  Check(id == g_open.id, "another-forgotten");
  g_nfs_file.forgotten = true;
}
bool HiddenFiles::IsSuspect(int64_t id) const {
  Check(id == g_open.id, "suspicion-of-another");
  return g_open.suspect;
}
// NOLINTEND(readability-convert-member-functions-to-static)

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

// Two private members of DirCacheFS: `fs` is its `this`.
//
// The stop's: if the mount is gone it closes the files that are open yet, and
// then removes what it has of hidden names.
void LeaveHiddenNames(void *absl_nonnull fs, Request &) __asm__(
    "_ZN4dcfs10DirCacheFS16LeaveHiddenNamesERNS_7RequestE");
void LeaveHiddenNames(void *absl_nonnull, Request &) {
  ++g_nfs_file.stops;
  g_nfs_file.open_at_the_stop = g_open.kernel.open;
}

// Each name of the file is gone, or it waits.
void RemoveHiddenNames(void *absl_nonnull fs, Request &, uint64_t ino) __asm__(
    "_ZN4dcfs10DirCacheFS17RemoveHiddenNamesERNS_7RequestEm");
void RemoveHiddenNames(void *absl_nonnull, Request &, uint64_t ino) {
  Check(ino == kFileIno, "names-of-another");
  Check(g_open.transactions == 0, "names-in-a-transaction");
  Check(Any(!g_open.exists, g_open.links_there != 0, g_nfs_file.row_given_back),
        "file-lost-with-a-row");
  // The client gives a file that is open a name of its own instead.
  Check(g_open.kernel.open <= g_nfs_file.may_be_open, "removed-while-open");
  ++g_nfs_file.removals;
  if (!g_open.exists || Either("no-name-to-remove")) return;
  // Each is a mutation of the file too.
  g_open.known = false;
  g_open.mutation_row = true;
  Committed(!g_open.on_disk.mutation_row);
  g_open.change_unsynced = true;
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
