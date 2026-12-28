// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of the end of the written files' holds at a stop
// (written_stop_stubs.cc) keep for harness_written_stop.cc.

#ifndef TOOLS_PARSER_PROOF_WRITTEN_STOP_GHOST_H_
#define TOOLS_PARSER_PROOF_WRITTEN_STOP_GHOST_H_

namespace dcfs {

struct WrittenStopGhost {
  // How often the kernel was asked whether an open file of it is left, whether
  // it could not say, and whether it said that none is.
  int asked = 0;
  bool ask_failed = false;
  bool none_left = false;
  // How often it was said that the kernel could not be asked.
  int warned = 0;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern WrittenStopGhost g_written_stop __asm__("proof_written_stop_ghost");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_WRITTEN_STOP_GHOST_H_
