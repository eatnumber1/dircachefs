// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of a create (make_stubs.cc) keep for harness_create.cc and
// harness_tmpfile.cc.
#ifndef TOOLS_PARSER_PROOF_MAKE_GHOST_H_
#define TOOLS_PARSER_PROOF_MAKE_GHOST_H_

#include <cstdint>

namespace dcfs {

struct MakeGhost {
  // Whether the backing filesystem made the file and dcfs recorded it.
  bool made = false;
  // Whether the row was deleted again, or that was refused.
  bool deleted = false;
  bool delete_refused = false;
  // Whether the caller of CreateChild said that the file is open for writing.
  // (An unnamed one is.)
  bool said_writable = false;
  // The generation that the last read of the file's row gave, or -1 if it
  // failed. Before a read it is what dcfs never notes.
  int64_t generation = -2;
  // Whether the create asked only to read, and whether its hold then needs no
  // row even with the cache's mark there: no read moves an access time, or the
  // open joins others and a mutation's row tells the next start as much.
  bool only_reads = false;
  bool needs_no_row = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern MakeGhost g_make __asm__("proof_make_ghost");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_MAKE_GHOST_H_
