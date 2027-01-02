// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A dirty table of a few rows that a sync point (dcfs/sync_point.cc) walks, and
// what becomes of each row as the walk looks at it, for the harness and the
// stubs of the table and of the looks (proof_only/sync_table_stubs.cc). Nothing
// here is a symbol: the harness goes through all the cases.
#ifndef TOOLS_PARSER_PROOF_SYNC_TABLE_GHOST_H_
#define TOOLS_PARSER_PROOF_SYNC_TABLE_GHOST_H_

#include <array>
#include <cstddef>
#include <cstdint>

#include "dcfs/metadata_cache.h"

namespace dcfs {

enum class Fate {
  // The look passes it, whether for its age or for what failed.
  kPassed,
  // It is synced, and its row goes, or stays: then a directory is looked at
  // once more, and passed.
  kSynced,
  kSyncedAndStays,
  // A new object, whose directory's fsync covers it.
  kCoveredNew,
  // It has outlived its inode, and goes with those found durable.
  kOutlived,
};

struct GhostRow {
  DirtyRow row;
  Fate fate = Fate::kPassed;
  bool there = true;
  bool synced = false;
  // How often the walks have passed it since the point began, and in the walk
  // of all directories that comes after the changed ones'.
  int passed = 0;
  bool passed_as_new = false;
};
inline constexpr size_t kTableRows = 3;

struct SyncTableGhost {
  std::array<GhostRow, kTableRows> rows;
  // The table's clock as the point began.
  uint64_t began = 0;
  // Whether the point found a new object there as it began.
  bool any_new = false;
  // BackingFilesystem::name_brings_object.
  bool name_brings_object = false;
  // The walk of the new objects has begun; and that of the others.
  bool new_objects = false;
  bool others = false;
  // What ListCoveredNew found last, to be cleared at once.
  std::array<bool, kTableRows> found = {};
  bool found_any = false;
  int64_t gone = 0;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern SyncTableGhost g_table __asm__("proof_sync_table_ghost");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_SYNC_TABLE_GHOST_H_
