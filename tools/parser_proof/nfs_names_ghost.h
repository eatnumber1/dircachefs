// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of a request that changes names keep beside names_ghost.h if
// SOURCE is on NFS (nfs_names_stubs.cc). The links of Object are those that
// programs may know of, without the hidden names that dcfs gives.
#ifndef TOOLS_PARSER_PROOF_NFS_NAMES_GHOST_H_
#define TOOLS_PARSER_PROOF_NFS_NAMES_GHOST_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/cache_invariant.h"
#include "tools/parser_proof/names_ghost.h"

namespace dcfs {

// Of a directory whose names change.
struct NfsDirectory {
  // Whether no hidden name waits in it, nor is in the way of a name; and
  // whether none is to be given back.
  bool quiet = false;
  bool none_taken = false;
  // Whether a hidden name waits in it to be removed, and whether that was
  // tried.
  bool waits = false;
  bool waiting_tried = false;
  // Whether it is a name of the object at kDestination, which has others.
  bool waits_for_the_object = false;
  // Whether dcfs took a name in it from a file, that object or another, and has
  // it to give back. Both are suspect then, and durably dirty.
  bool taken = false;
  bool taken_from_the_object = false;
  // Whether a name in it that dcfs took from a file is a file's again.
  bool settled = false;
  // Whether a modification time is kept for it, which is then given back to it.
  bool time_kept = false;

  bool operator==(const NfsDirectory &) const = default;
};

// What comes of a rename over a directory that has hidden names alone, once it
// was refused: nothing, or the names went and the second one does this. A run
// for each.
enum class OnceEmptied : uint8_t {
  kNever = 0,
  kDone,
  kFails,
  kFailsButChanges,
};

struct NfsNamesGhost {
  // By their place in Names::objects.
  std::array<NfsDirectory, kObjects> directories = {};
  // By name: whether a hidden name that was in its way moved.
  std::array<bool, kNames> way_given = {};
  // Whether the server said, after the request's syscall failed, that it has
  // the name.
  bool is_there = false;
  // By object: whether it was noted that it gets a name in a directory of which
  // the NFS client may have a name of its own (NoteNamedInLateDirectory).
  std::array<bool, kObjects> late_noted = {};
  // By object: whether it is one of those of which nothing is recorded, as the
  // NFS client may have a name of it that no listing has shown yet
  // (HiddenFiles::IsLate). Such an object is suspect.
  std::array<bool, kObjects> late = {};

  // Of a rename: whether the file that the new name held has a hidden name, and
  // had one when it lost the new name; and whether the rename is made with one
  // for it (ReplaceAt).
  bool hidden = false;
  bool was_hidden = false;
  // Whether that is chosen for the run: it has none, or it has one from the
  // start.
  bool hides_as_chosen = false;
  bool hides = false;
  // Whether the rename failed and left that file without the name.
  bool left_taken = false;
  // Whether the directory that it held was emptied of hidden names, so that the
  // rename may be asked for once more; whether the note of it is gone, or could
  // not be read, and what was suspected of it.
  OnceEmptied once_emptied = OnceEmptied::kNever;
  bool emptied = false;
  bool note_forgotten = false;
  bool note_unread = false;
  bool suspicion_ended = false;
  // Whether fills that read its files before that are refused.
  bool fills_refused = false;
  // Whether dcfs asked, after its last call on the server, if the client made a
  // name of its own; whether it may have; and whether then both objects are
  // suspect, the listing is to be read again, and a reading that was
  // interrupted is dropped.
  bool client_asked = false;
  bool client_made = false;
  bool suspected = false;
  bool listed_again = false;
  bool reading_dropped = false;
  // Whether what dcfs knows of the opens of the file that moved is of its new
  // name.
  bool opens_follow = false;

  bool operator==(const NfsNamesGhost &) const = default;
};
extern NfsNamesGhost g_nfs_names __asm__("proof_nfs_names_ghost");

// A change that dcfs makes of a hidden name in `directory` by itself, of the
// file at `file` or of another, or one that fails before it begins or after. It
// is a mutation as BeginMutation's stub has it. Whether it was made.
bool ChangedByDcfs(InodeId directory, std::optional<size_t> file);

// That `name` is ready for a change of what it holds.
void EachClauseOfTheReady(size_t name, ClauseSink says);
// After a request that may have changed that.
void CheckNameWasPrepared(size_t name);
// After a request, of the directory of `name`.
void CheckTimeIsTheServers(size_t name);

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_NFS_NAMES_GHOST_H_
