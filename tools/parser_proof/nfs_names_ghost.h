// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of a request that changes names keep beside names_ghost.h if
// SOURCE is on NFS (nfs_names_stubs.cc). The links of Object are those that
// programs may know of, without the hidden names that dcfs gives.
#ifndef TOOLS_PARSER_PROOF_NFS_NAMES_GHOST_H_
#define TOOLS_PARSER_PROOF_NFS_NAMES_GHOST_H_

#include <array>
#include <cstddef>

#include "tools/parser_proof/names_ghost.h"

namespace dcfs {

// Of a directory whose names change.
struct NfsDirectory {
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
};

struct NfsNamesGhost {
  // By their place in Names::objects.
  std::array<NfsDirectory, kObjects> directories = {};
  // Whether no hidden name waits, nor is in the way of a name.
  bool quiet = false;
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
};
extern NfsNamesGhost g_nfs_names __asm__("proof_nfs_names_ghost");

// After a request that may have changed what `name` holds.
void CheckNameWasPrepared(size_t name);
// After a request, of the directory of `name`.
void CheckTimeIsTheServers(size_t name);

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_NFS_NAMES_GHOST_H_
