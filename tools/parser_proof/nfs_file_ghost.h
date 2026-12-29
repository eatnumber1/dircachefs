// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of a close, a last FORGET and a stop keep beside open_ghost.h
// if SOURCE is on NFS (nfs_file_stubs.cc): a server that forgets a file with
// its last name, so that dcfs keeps a removed file that is needed by a hidden
// name. The links of the file are those that programs may know of.
#ifndef TOOLS_PARSER_PROOF_NFS_FILE_GHOST_H_
#define TOOLS_PARSER_PROOF_NFS_FILE_GHOST_H_

#include <cstdint>

#include "dcfs/context.h"

namespace dcfs {

// The file's inode number on the server. Chosen: any but the nodeid.
inline constexpr uint64_t kFileIno = 20;

struct NfsFileGhost {
  // Whether dcfs was told that the kernel has forgotten the file, from when on
  // a hidden name of it waits to be removed.
  bool forgotten = false;
  // How often it was asked for that the file's hidden names go.
  int removals = 0;
  // How many descriptors of the file may be open then: those of removals that
  // nobody could read.
  int may_be_open = 0;
  // Whether a resolve gave the removed file its row back: that stays then, as
  // on any SOURCE, also if the name that it found has gone since.
  bool row_given_back = false;
  // How often the stop came to the hidden names, and how many descriptors of
  // the file were open then.
  int stops = 0;
  int open_at_the_stop = 0;
};
extern NfsFileGhost g_nfs_file __asm__("proof_nfs_file_ghost");

// Makes SOURCE one on NFS. What it has of hidden names is the stubs'.
void PutHiddenFiles(Context &ctx);

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_NFS_FILE_GHOST_H_
