// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of a stop (stop_stubs.cc) keep for harness_stop.cc.
#ifndef TOOLS_PARSER_PROOF_STOP_GHOST_H_
#define TOOLS_PARSER_PROOF_STOP_GHOST_H_

#include <cstdint>

namespace dcfs {

// What dcfs has of the file after the opens' end, before the steps after it.
struct AfterTheOpens {
  // Whether the reopen of the shared descriptor or the open that asks failed,
  // and whether a last record or the hold's row did.
  bool ask_failed = false;
  bool hold_failed = false;
  // How often the file's writes had ended.
  int writes_ended = 0;
  bool open_files = false;
  bool removed = false;
  bool written = false;
  // The descriptors that are no O_PATH ones, a bit for each.
  uint32_t open_fds = 0;
  // How often a reopen was tried.
  int reopens = 0;
  // A written file's descriptor, and the hold's row.
  bool written_holds = false;
  bool hold_row = false;
};

struct StopGhost {
  // The mount is gone: no program has a file of it open.
  bool mount_gone = false;
  // An open file of dcfs's that a declined READ made, which the stop leaves: a
  // bit for its number.
  uint32_t own_fd = 0;

  // Whether the open file that asks for the lease was made, a bit for its
  // number, and whether the answer was that no other is left.
  bool reader_made = false;
  bool reader_failed = false;
  uint32_t reader = 0;
  bool asked = false;
  // Whether the kernel could not say it, and how often that was said.
  bool lease_failed = false;
  int warned = 0;
  bool none_left = false;

  // How often dcfs heard what no program was told of the writes, how often that
  // was a failed one, and how often of the open file that asks.
  int heard = 0;
  int failed_writes = 0;
  int heard_of_reader = 0;

  // The last reader's record, and whether it was refused.
  int records = 0;
  bool record_failed = false;

  // The steps of DESTROY after the opens, in their order, and what the first of
  // them found.
  int steps = 0;
  AfterTheOpens found;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern StopGhost g_stop __asm__("proof_stop_ghost");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_STOP_GHOST_H_
