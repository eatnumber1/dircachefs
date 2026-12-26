// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of a start after a crash or a stop (start_stubs.cc) keep for
// its harnesses: what the last run left in the cache's database, and what is
// true of the objects on the backing filesystem.
#ifndef TOOLS_PARSER_PROOF_START_GHOST_H_
#define TOOLS_PARSER_PROOF_START_GHOST_H_

#include <array>
#include <cstddef>
#include <cstdint>

#include "dcfs/metadata_cache.h"

namespace dcfs {

// One object's rows: its attributes, its dirty row and its held_inodes row.
struct StartRow {
  bool there = true;
  // Whether the attributes are marked current, and whether they are what the
  // backing filesystem has now.
  bool known = false;
  bool fresh = false;
  // Whether anything else that is cached of it (its names, its listing, its
  // xattrs, its target) is not what the backing filesystem has: any of it, or
  // the capability, which a mapping can remove, alone.
  bool rest_old = false;
  bool capability_old = false;
  // The dirty row, and its reason: a mutation's, an unseen store's, or neither,
  // which is an access time's.
  bool dirty = false;
  bool mutation = false;
  bool store = false;
  bool carried = false;
  // What it needs (dirty.needs): whether a write may have grown the file, and
  // whether its data is known to be lost, so that no sync clears the row.
  bool grown = false;
  bool lost = false;
  // The hold: an open's or a written one, and whether it has a copy of the
  // attributes that were current at the open.
  bool held = false;
  bool written = false;
  bool copied = false;
};

// The object itself.
struct StartObject {
  // Whether its attributes are those that the open copied.
  bool as_copied = false;
  // Whether an access time, or data that a mapping stored, is in the backing
  // filesystem's memory alone, so that a power cut may undo it.
  bool read_since = false;
  bool stored_since = false;
  // What a statx says of its links, and whether its times are times.
  uint32_t links = 0;
  bool times_are_times = false;
  // Whether a fill of it may record (CanFill).
  bool fill_allowed = false;
  // Whether it is a regular file, and whether its row says that it has neither
  // a link nor a name.
  bool regular = false;
  bool unnamed = false;
};

// cache_state's word on which boot, or which mount of the source, the last
// start saw.
enum class LastSeen : uint8_t { kNone, kThis, kAnother };

inline constexpr size_t kStartRows = 2;
// The objects' ids, in the order of the rows.
inline constexpr std::array<InodeId, kStartRows> kStartIds = {3, 7};

// This boot's id, this mount's, and the connection of held_mounts.
inline constexpr char kThisBoot = 'b';
inline constexpr uint64_t kThisMount = 5;
inline constexpr uint32_t kHeldMount = 9;

struct StartDatabase {
  std::array<StartRow, kStartRows> rows;
  // cache_state.clean_shutdown.
  bool clean = false;
  LastSeen boot = LastSeen::kNone;
  LastSeen mount = LastSeen::kNone;
  // Whether held_mounts has the row of an earlier run's connection.
  bool held_mount = false;
};

struct StartGhost {
  std::array<StartObject, kStartRows> objects;
  StartDatabase db;
  // The commits: whether the last outermost one was durable (kSync).
  bool durable = false;
  // Whether the last run had stopped cleanly.
  bool clean_before = false;
  int transactions = 0;
  // Whether a statement's failure has ended the whole transaction.
  bool ended = false;
  // Whether any call failed, or answered less than it could.
  bool failed = false;
  // Whether a read of an object's row failed.
  bool row_not_read = false;
  // Which objects were read by handle, and when a fill of them began.
  std::array<bool, kStartRows> read = {};
  bool fill_begun = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern StartGhost g_start __asm__("proof_start_ghost");

// Whether the database says that the machine rebooted since the last run.
bool Rebooted();

// The row and the object of `id`, which is one of kStartIds.
size_t StartIndex(InodeId id);

// What every start relies on finding, and so what each commit of this one must
// leave, since it may be the last before a crash:
// - the attributes of a held object are unknown;
// - what is cached and is not what the backing filesystem has is owed: a dirty
//   row says so, one that the next start will recover, so none that is carried
//   or that a clean shutdown makes it trust;
// - whatever a power cut may undo is owed: by a dirty row, or by the hold it
//   came through.
void CheckNothingOwedIsLost();
// The same as an assumption, of what the last run left.
void AssumeNothingOwedIsLost();

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_START_GHOST_H_
