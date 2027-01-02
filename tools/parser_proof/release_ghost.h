// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of a file's last release (release_stubs.cc) keep for its
// harness: the released inode's row, its hold and its dirty row, as the
// database has them, and what was read of the file.
#ifndef TOOLS_PARSER_PROOF_RELEASE_GHOST_H_
#define TOOLS_PARSER_PROOF_RELEASE_GHOST_H_

#include <linux/stat.h>

#include <cstdint>

#include "absl/base/nullability.h"
#include "bedrock/fd.h"

namespace dcfs {

// The rows of the inode, which a transaction changes and a failed one leaves.
struct ReleasedRows {
  // Whether the cache takes the attributes for current, and whether they are
  // this release's statx.
  bool known = false;
  bool recorded = false;
  // Whether the inode has a row in `dirty`, and one in `held_inodes`.
  bool dirty = false;
  bool held = false;
  // Whether this release recorded the extended attributes.
  bool xattrs = false;
};

struct ReleaseGhost {
  // The inode (cache::InodeId, whose header a stub of a table must do without:
  // written_table_stub.cc).
  int64_t id = 0;
  const FileDescriptor *absl_nullable fd = nullptr;
  // Whether the inode has a row in `inodes`, without which it has none in
  // `held_inodes`.
  bool exists = false;
  // Whether a read of that row failed; and whether that did, or a statement, a
  // begin or a commit.
  bool row_unread = false;
  bool database_failed = false;
  ReleasedRows rows;
  // Whether that in `dirty` is a mutation's.
  bool mutation_row = false;
  // Whether it had one in `held_inodes` when the release began.
  bool had_hold = false;
  // Whether the held row has a copy of the attributes, and whether the statx
  // is equal to it.
  bool copied = false;
  bool same = false;

  // How many transactions are open, one in another, and whether a failed
  // statement has ended them all.
  int transactions = 0;
  bool ended = false;

  // Whether no mutation of the inode began, ended or is in flight since the
  // snapshot, and the snapshot (CacheFill::seq).
  bool fill_allowed = false;
  uint64_t snapshot = 0;
  bool has_snapshot = false;
  // Whether CanFill said yes, and the file was not read since.
  bool may_record = false;
  // Whether the fill guard was advanced (cache::Touch).
  bool guard_advanced = false;

  // What the statx answers, whether its times are times, and whether it was
  // asked and answered.
  struct statx stx = {};
  bool times_are_times = false;
  bool asked = false;
  bool answered = false;
  // What each that failed told, as it lies in memory (raw_answer.h, Inlined; 0
  // if it did not): the statx, the question whether the extended attributes
  // are recorded, their read, and that of the hold's copy.
  uintptr_t unread = 0;
  uintptr_t whole_unknown = 0;
  uintptr_t xattrs_unread = 0;
  uintptr_t copy_unread = 0;
  // Whether the extended attributes were read, and how that ended.
  bool xattrs_read = false;
  bool xattrs_answered = false;

  // Whether the hold was asked to end, after which nothing is read.
  bool hold_ends = false;
  // How often.
  int asked_to_end = 0;

  // Whether the kernel may store to the inode unseen; whether that is because
  // it is kept for a dead connection, or was written and is not forgotten.
  bool unseen = false;
  bool dead = false;
  bool written = false;
  // Whether the table of the written files has it (WrittenFiles).
  bool in_written_files = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern ReleaseGhost g_release __asm__("proof_release_ghost");

// Whether `stx` is what the statx answered: by the fields that the harness
// leaves to be any value, not by all.
bool IsTheReleasedStatx(const struct statx &stx);

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_RELEASE_GHOST_H_
