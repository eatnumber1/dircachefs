// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the database does in harness_hidden_memory.cc.
#ifndef TOOLS_PARSER_PROOF_HIDDEN_MEMORY_GHOST_H_
#define TOOLS_PARSER_PROOF_HIDDEN_MEMORY_GHOST_H_

namespace dcfs {

// Whether it refuses the note.
struct HiddenMemoryGhost {
  bool refuses = false;
};
extern HiddenMemoryGhost g_hidden_memory;

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_HIDDEN_MEMORY_GHOST_H_
