// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What `dcfs stats` asked and printed (proof_only/command_stubs.cc).
#ifndef TOOLS_PARSER_PROOF_COMMAND_GHOST_H_
#define TOOLS_PARSER_PROOF_COMMAND_GHOST_H_

#include <cstdint>

namespace dcfs {

struct CommandGhost {
  // Whether a call failed: the open, the ioctl, or the writing.
  bool failed;
  bool open;
  // What the daemon answered.
  int64_t requests;
  bool answered;
  // The text that was printed, if one was: Prometheus's, or a person's.
  int printed;
  bool prometheus;
};
// Named proof_ so that llvm-extract keeps its definition (crux.bzl).
extern CommandGhost g_command __asm__("proof_command");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_COMMAND_GHOST_H_
