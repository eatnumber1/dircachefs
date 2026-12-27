// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of a close (flush_stubs.cc) keep for harness_flush.cc.
#ifndef TOOLS_PARSER_PROOF_FLUSH_GHOST_H_
#define TOOLS_PARSER_PROOF_FLUSH_GHOST_H_

#include "absl/base/nullability.h"
#include "bedrock/fd.h"

namespace dcfs {

struct FlushGhost {
  // How often the server was asked, through which descriptor, and the errno
  // that it told, or 0.
  int flushes = 0;
  const FileDescriptor *absl_nullable through = nullptr;
  int server_error = 0;
  // Whether dcfs asked what a sync point was told of a failed write that no
  // program was, and that errno, or 0.
  bool asked_untold = false;
  int untold_error = 0;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern FlushGhost g_flush __asm__("proof_flush_ghost");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_FLUSH_GHOST_H_
