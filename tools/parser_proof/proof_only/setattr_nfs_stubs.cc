// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a SETATTR on NFS does besides (dcfs/hidden_files.h), for
// harness_setattr.cc: the modification time that dcfs keeps of a directory,
// to give it back after a change of its own, goes.
#include <cstdint>

#include "dcfs/hidden_files.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/setattr_ghost.h"
#include "tools/parser_proof/xattr_request_ghost.h"

namespace dcfs {

// (The class is dcfs's own, which has it as a member.)
// NOLINTNEXTLINE(readability-convert-member-functions-to-static)
void HiddenFiles::DropTime(int64_t directory) {
  Check(directory == kRequestInode, "time-of-another");
  Check(g_request.succeeded, "kept-time-dropped-early");
  // The read would give it back.
  Check(!g_setattr.read_after, "kept-time-dropped-late");
  g_setattr.kept_time_dropped = true;
}

}  // namespace dcfs
