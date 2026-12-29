// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the proof of a release's counts (harness_release_file.cc) and its stubs
// (release_file_stubs.cc) both see, beside open_ghost.h.

#ifndef TOOLS_PARSER_PROOF_RELEASE_COUNTS_GHOST_H_
#define TOOLS_PARSER_PROOF_RELEASE_COUNTS_GHOST_H_

#include <linux/stat.h>

#include <cstdint>

namespace dcfs {

struct ReleaseCounts {
  // How often each came: the last reader's record, and the end of what is kept
  // of failed writes.
  int records = 0;
  int errors_ended = 0;
  // Whether a read of the file succeeded, its answer, and whether that says
  // that the file has no link.
  bool read = false;
  struct statx stx{};
  bool unlinked = false;
  // On NFS: whether the row was read for its links before the last open ended,
  // and whether it had none, whatever a read of the file says.
  bool name_looked_up = false;
  bool has_no_name = false;
  // How often the row was read otherwise, and whether the first read failed.
  int row_reads = 0;
  bool row_unread = false;
  // Whether the row was deleted.
  bool deleted = false;
  // Whether the snapshot of a fill of the extended attributes was taken, its
  // number, and whether a read of them since gave a set.
  bool fill_begun = false;
  uint64_t snapshot = 0;
  bool xattrs_read = false;
  // How often the file was asked for its attributes, whatever came of it, and
  // for its extended ones; and how often a set of these was given to be
  // recorded.
  int attrs_asked = 0;
  int xattrs_asked = 0;
  int fills = 0;
  // What each that failed told, as it lies in memory (raw_answer.h, Inlined; 0
  // if it did not): the read before the writes ended, the last reader's record,
  // the extended attributes' one, the row's read and its delete.
  uintptr_t unread = 0;
  uintptr_t unrecorded = 0;
  uintptr_t xattrs_unrecorded = 0;
  uintptr_t row_unread_as = 0;
  uintptr_t undeleted = 0;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern ReleaseCounts g_counts __asm__("proof_release_counts");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_RELEASE_COUNTS_GHOST_H_
