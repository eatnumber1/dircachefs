// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the proof of a close (harness_flush.cc) needs beside open_stubs.cc: the
// server's answer and the write errors that nobody was told of. Each stub is
// the contract of the function it is linked over: any answer that it may give.
#include <cstdint>

#include "absl/status/status.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/flush_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/open_ghost.h"

namespace dcfs {

FlushGhost g_flush;

absl::Status FlushFd(const FileDescriptor &fd) {
  ++g_flush.flushes;
  g_flush.through = &fd;
  if (!Either("flush")) return absl::OkStatus();
  absl::Status told = AnyErrno();
  g_flush.server_error = *GetErrnoFromStatus(told);
  return told;
}

int UntoldWriteError(const Context &, InodeId id) {
  Check(id == g_open.id, "untold-inode");
  Check(g_flush.flushes == 1, "untold-before-the-servers-answer");
  g_flush.asked_untold = true;
  if (!Either("untold")) return 0;
  constexpr uint32_t kMostErrno = 4095;
  uint32_t err = Any32("untold-errno");
  Assume(err > 0 && err <= kMostErrno);
  g_flush.untold_error = static_cast<int>(err);
  return g_flush.untold_error;
}

}  // namespace dcfs
