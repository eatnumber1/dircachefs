// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whether an object is suspect (dcfs/hidden_files.h), for suspect_ghost.h: what
// makes it so is harness_hidden_memory.cc's.
#include <cstdint>

#include "dcfs/hidden_files.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/suspect_ghost.h"

namespace dcfs {

SuspectGhost g_suspect;

// (The class is dcfs's own, which has it as a member.)
// NOLINTNEXTLINE(readability-convert-member-functions-to-static)
bool HiddenFiles::IsSuspect(int64_t id) const {
  Check(id == g_suspect.id, "suspicion-of-another");
  return g_suspect.is;
}

}  // namespace dcfs
