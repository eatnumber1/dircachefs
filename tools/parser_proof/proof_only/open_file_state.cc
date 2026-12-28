// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/parser_proof/open_file_state.h"

#include <cstdint>

#include "absl/status/status.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/open_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"

namespace dcfs {

absl::Status Kernel::DropAttributes(uint64_t /*inode*/) {
  g_open.dropped = true;
  g_open.marked_when_dropped = g_open.marked;
  if (Either("drop")) {
    absl::Status failed = AnyErrno();
    g_open.undropped = Inlined(failed);
    return failed;
  }
  return absl::OkStatus();
}

}  // namespace dcfs
