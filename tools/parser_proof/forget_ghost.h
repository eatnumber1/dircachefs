// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the proof of a file's last FORGET (harness_forget.cc) and its stubs
// (forget_stubs.cc) both see, beside open_ghost.h.

#ifndef TOOLS_PARSER_PROOF_FORGET_GHOST_H_
#define TOOLS_PARSER_PROOF_FORGET_GHOST_H_

#include <array>
#include <cstddef>
#include <cstdint>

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
  // What failed, as it lies in memory (raw_answer.h, Inlined; 0 if it did not):
  // the first reads of the row, the delete of the row, and the new row of an
  // object that a link named.
  static constexpr size_t kMostReads = 2;
  std::array<uintptr_t, kMostReads> rows_unread{};
  size_t row_reads = 0;
  uintptr_t undeleted = 0;
  uintptr_t unnamed = 0;
  // How many statxes had a time that is no time, and of how many that was told.
  int bad_times = 0;
  int bad_times_told = 0;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern ForgetGhost g_forget __asm__("proof_forget_ghost");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_FORGET_GHOST_H_
