// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of a removal keep beside removal_ghost.h if SOURCE is on NFS
// (nfs_removal_stubs.cc): a server that forgets a file with its last name, so
// that dcfs renames a file that is needed to a hidden name. The links of
// Backing are those that programs may know of, without the hidden ones.
#ifndef TOOLS_PARSER_PROOF_NFS_REMOVAL_GHOST_H_
#define TOOLS_PARSER_PROOF_NFS_REMOVAL_GHOST_H_

#include <cstdint>

namespace dcfs {

// The inode number of a file whose hidden name waits to be removed. Chosen: any
// other than those of the parent and the child.
inline constexpr uint64_t kWaitingIno = 20;

struct NfsRemovalGhost {
  // Whether a name waits in the parent, and whether it was tried to remove it.
  bool waits = false;
  bool waiting_tried = false;
  // Whether the child was opened by the name since the kernel last forgot it.
  // (A file that is closed since may be mapped still.)
  bool opened_by_name = false;
  // Whether the child has a hidden name, from before or by this request.
  bool hidden = false;
  // Whether this request gave it one.
  bool hidden_now = false;
  // Whether hiding it was tried, and was refused.
  bool hiding_refused = false;
  // Whether dcfs changed the parent by itself after the removal was asked for.
  bool changed_later = false;
  // The links of the child, before the request.
  uint64_t links_before = 0;
  // Whether a modification time is kept for the parent, and for the child.
  bool parent_time_kept = false;
  bool child_time_kept = false;
  // Whether dcfs asked, after its last call on the server, if the client made a
  // name of its own; whether it may have; and whether then both
  // objects are suspect, the listing is to be read again, and a reading that
  // was interrupted is dropped.
  bool client_asked = false;
  bool client_made = false;
  bool suspect = false;
  bool listed_again = false;
  bool reading_dropped = false;
  // Whether it was tried to empty a directory of hidden names, and done, so
  // that its removal may be asked for once more; whether the note of a removed
  // one is gone, or could not be read, and what was suspected of it.
  bool emptying_tried = false;
  bool emptied = false;
  bool note_forgotten = false;
  bool note_unread = false;
  bool suspicion_ended = false;
  // Whether fills that read its files before that are refused.
  bool fills_refused = false;
};
extern NfsRemovalGhost g_nfs __asm__("proof_nfs_removal_ghost");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_NFS_REMOVAL_GHOST_H_
