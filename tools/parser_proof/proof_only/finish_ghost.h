// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of the end of a run (finish_stubs.cc) keep for
// harness_finish_run.cc.

#ifndef TOOLS_PARSER_PROOF_PROOF_ONLY_FINISH_GHOST_H_
#define TOOLS_PARSER_PROOF_PROOF_ONLY_FINISH_GHOST_H_

#include <cstdint>

namespace dcfs {

// What the database has of the end of a run.
struct FinishRows {
  // cache_state.clean_shutdown.
  bool clean = false;
  // Whether held_mounts has the row of this mount's connection.
  bool held_mount = false;
};

struct FinishGhost {
  // The connection of the mount.
  uint32_t connection = 0;
  // Whether a hold of a file has a mutation's row beside it.
  bool held_mutation_row = false;

  FinishRows rows;
  int transactions = 0;
  // Whether the failures that were heard are in their rows, and whether the
  // checkpoint was made, after that.
  bool failures_recorded = false;
  bool checkpointed = false;
  // Whether any call failed.
  bool failed = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern FinishGhost g_finish __asm__("proof_finish_ghost");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_PROOF_ONLY_FINISH_GHOST_H_
