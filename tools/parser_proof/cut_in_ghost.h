// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Where another thread cuts in on the one that crux has
// (proof_only/cut_in_stubs.cc).
#ifndef TOOLS_PARSER_PROOF_CUT_IN_GHOST_H_
#define TOOLS_PARSER_PROOF_CUT_IN_GHOST_H_

namespace dcfs {

struct CutInGhost {
  // How often a mutex was about to be locked, or had been given back.
  int moments = 0;
  // Whether the other has yet to cut in, and at the moment of which number.
  bool to_come = false;
  int at = 0;
};
// Named proof_ so that llvm-extract keeps its definition (crux.bzl).
extern CutInGhost g_cut_in __asm__("proof_cut_in");

// What the other does, all of it: the harness has the body.
void CutIn();

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_CUT_IN_GHOST_H_
