// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the proof of a file's last FORGET (harness_forget.cc) and its stubs
// (forget_stubs.cc) both see, beside open_ghost.h.

#ifndef TOOLS_PARSER_PROOF_FORGET_GHOST_H_
#define TOOLS_PARSER_PROOF_FORGET_GHOST_H_

namespace dcfs {

struct ForgetGhost {
  // Whether the inode's fill guard advanced (AdvanceGuard), and whether a
  // snapshot of the guards was taken after that.
  bool guard_advanced = false;
  bool has_snapshot = false;
  // Whether the times of the last statx are times.
  bool times_are_times = false;
  // Whether the cache says that the file has no capability.
  bool no_capability = false;
  // Whether the row was deleted.
  bool deleted = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern ForgetGhost g_forget __asm__("proof_forget_ghost");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_FORGET_GHOST_H_
