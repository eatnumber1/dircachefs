// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of the metadata cache (cache_stubs.cc) keep for the harnesses
// of the functions that read the backing filesystem and record what they read:
// one inode's row, the transaction, and the fill.
#ifndef TOOLS_PARSER_PROOF_CACHE_GHOST_H_
#define TOOLS_PARSER_PROOF_CACHE_GHOST_H_

#include <linux/stat.h>

#include <cstdint>

#include "dcfs/metadata_cache.h"

namespace dcfs {

// The attributes of the row: whether the cache takes them for current, and
// whether they are those of this run's statx.
struct AttrRow {
  bool known = false;
  bool recorded = false;
  // Whether a directory's negative dentries stay, and whether the extended
  // attributes that the cache has stay current.
  bool negatives_kept = true;
  bool xattrs_kept = true;
};

struct CacheGhost {
  InodeId id = 0;
  AttrRow row;
  // How many transactions are open, one in another.
  int transactions = 0;

  // Whether no mutation of the inode began, ended or is in flight since the
  // snapshot, and the snapshot (FillSnapshot::seq).
  bool fill_allowed = false;
  uint64_t snapshot = 0;
  bool has_snapshot = false;
  // Whether CanFill said yes in the transaction that is open.
  bool may_record = false;
  // Whether CanFill may be asked before the transaction: for a function that
  // was given what it records, and waits for nothing between the two.
  bool no_read_since_the_fill = false;

  // What the statx answers, whether its times are times, and whether it was
  // asked and answered.
  struct statx stx = {};
  bool times_are_times = false;
  bool asked = false;
  bool answered = false;
  // Whether the answer is without dcfs's own hidden names (SettleStat).
  bool settled = false;

  // Whether the kernel may store to the inode unseen.
  bool unseen = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern CacheGhost g_cache __asm__("proof_cache_ghost");

// Whether `stx` is what the statx answered: by the fields that the stubs leave
// to be any value, not by all.
bool IsTheStatx(const struct statx &stx);

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_CACHE_GHOST_H_
