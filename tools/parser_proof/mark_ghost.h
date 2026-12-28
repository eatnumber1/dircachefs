// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The directory of the cache's mark (dcfs/cache_mark.h), as the calls on it
// leave it (proof_only/mark_stubs.cc).
#ifndef TOOLS_PARSER_PROOF_MARK_GHOST_H_
#define TOOLS_PARSER_PROOF_MARK_GHOST_H_

namespace dcfs {

// The descriptor of the directory.
inline constexpr int kMarkDirectory = 3;

struct MarkGhost {
  // Whether the name is there, and whether the disk may still say, after a
  // power loss, that it is, and that it is not.
  bool there;
  bool maybe_there;
  bool maybe_gone;
  // Of the newest call of CacheMark: its system calls, its fsyncs, and the
  // errno of the one that failed, which is its last.
  int calls;
  int fsyncs;
  int error;
  // Descriptors of the mark itself that are open.
  int open;
};
// Named proof_ so that llvm-extract keeps its definition (crux.bzl).
extern MarkGhost g_mark __asm__("proof_mark");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_MARK_GHOST_H_
