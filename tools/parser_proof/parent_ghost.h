// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a proof about finding a directory's parent takes for the world: the
// directory above it, what the cache has of that, and what dcfs asked and was
// told (proof_only/parent_stubs.cc).
#ifndef TOOLS_PARSER_PROOF_PARENT_GHOST_H_
#define TOOLS_PARSER_PROOF_PARENT_GHOST_H_

#include <linux/fs.h>
#include <linux/stat.h>

#include <cstdint>

#include "dcfs/metadata_cache.h"

namespace dcfs {

// The directory that is asked about, the parent that the cache has of it, and
// the row of the directory that is found above it.
inline constexpr InodeId kAsked = 11;
inline constexpr InodeId kCachedParent = 12;
inline constexpr InodeId kFoundRow = 13;

// The row of the directory above, as a transaction changes it.
struct ParentRow {
  // Whether this request wrote it, and whether it made it.
  bool written = false;
  bool made = false;
  // Whether its attributes are taken for current.
  bool known = false;
  bool dirty = false;
  bool is_directory = false;
};

struct ParentGhost {
  // The numbers of the root and of the directory above, which may be the root:
  // two objects that are there have two numbers. And the generation of the
  // directory above, 0 where none is told or the file system has none.
  uint64_t root_ino = 0;
  uint64_t ino = 0;
  bool derived = false;  // the nodeid is made of the inode number
  bool has_generations = false;
  uint64_t gen = 0;
  bool is_the_root = false;

  // The directory above as WhyNamesCannotBeKept asks after it: what its statx
  // says beside its type, its flags, if dcfs was told them, and whether its
  // file system may have case-insensitive directories.
  uint64_t attributes = 0;
  int flags = 0;
  bool told_flags = false;
  bool has_casefold_directories = false;
  // Whether dcfs was told that it cannot keep the names in it.
  bool ToldOfUnkeptNames() const {
    return (attributes & STATX_ATTR_ENCRYPTED) != 0 ||
           (told_flags && (flags & FS_CASEFOLD_FL) != 0);
  }

  // Whether the directory that is asked about has a row, and whether that has
  // a name, in a directory of the cache.
  bool has_row = false;
  bool named = false;

  // Whether another change may have overlapped the reads, whether the kernel
  // may store to the directory above with no request, and whether the times
  // that were read are times.
  bool overlapped = false;
  bool unseen = false;
  bool times_are_times = false;

  // How many snapshots of a fill were taken, how many of them before anything
  // was read of the directory above, and which one dcfs used.
  uint64_t snapshots = 0;
  uint64_t read_after = 0;
  uint64_t snapshot = 0;
  // Whether the backing filesystem was asked for anything.
  bool asked = false;
  bool interrupted = false;

  bool in_transaction = false;
  ParentRow row;
  // Whether the parent was told to the model (ProtocolEvents).
  bool told = false;
};
extern ParentGhost g_parent __asm__("proof_parent_ghost");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_PARENT_GHOST_H_
