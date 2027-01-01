// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stand-ins of the look at a directory's side (side_stubs.cc) keep for
// harness_look_at_side.cc: the directory, and what is known of it.
#ifndef TOOLS_PARSER_PROOF_SIDE_GHOST_H_
#define TOOLS_PARSER_PROOF_SIDE_GHOST_H_

#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"

namespace dcfs {

// The directory that is looked at, and what is above it where it is below a
// name of mountpoints=: that name. Else the root is.
inline constexpr InodeId kLookedAt = 7;  // chosen: no other has it
inline constexpr InodeId kTheName = 8;   // chosen: no other has it

struct SideGhost {
  // The facts: what it is, and where.
  bool is_directory = false;
  bool is_below = false;
  // Whether its attributes are recorded, which shows it to be outside, with the
  // dirty mark that the first record makes (rule C).
  bool recorded = false;
  // Whether a request's look failed, so that the request goes on with the
  // directory, and nothing is known of the side since.
  bool owed = false;
  // Whether anything failed or came between, and whether a fill began whose
  // attributes were not asked for yet, and were.
  bool failed = false;
  bool began = false;
  bool read = false;
  bool asked = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern SideGhost g_side __asm__("proof_side_ghost");

// Where a look may wait, and when it has ended: what another request, whose own
// look failed, may find. It records a name of the directory if nothing says
// that the side is not known, and that needs the mark of the first record.
void CheckNoneIsMisled(const Context &ctx);

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_SIDE_GHOST_H_
