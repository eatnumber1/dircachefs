// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of a start after a crash or a stop (start_stubs.cc) keep for
// its harnesses: what the last run left in the cache's database, and what is
// true of the objects on the backing filesystem.
#ifndef TOOLS_PARSER_PROOF_PROOF_ONLY_START_GHOST_H_
#define TOOLS_PARSER_PROOF_PROOF_ONLY_START_GHOST_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "dcfs/metadata_cache.h"

namespace dcfs {

// One object's rows: its attributes, its dirty row and its held_inodes row.
struct StartRow {
  bool there = true;
  // Whether it says that the object has neither a link nor a name.
  bool unnamed = false;
  // Whether the attributes are marked current, and whether they are what the
  // backing filesystem has now.
  bool known = false;
  bool fresh = false;
  // Whether anything else that is cached of it (its names, its listing, its
  // xattrs, its target) is not what the backing filesystem has: any of it, or
  // the capability, which a mapping can remove, alone.
  bool rest_old = false;
  bool capability_old = false;
  // Whether an owner, a group or the ids of an xattr are cached as another
  // mapping of ids shows them. (`fresh` leaves that out.)
  bool ids_old = false;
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
  // Whether the cached names show it to be outside every name of
  // dcfs.mountpoints, this start's and the last one's.
  bool shown_outside = true;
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
  // Whether it is a regular file.
  bool regular = false;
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

// dcfs.mountpoints, and what cache_state.closed_mountpoints has of the last
// start.
enum class Names : uint8_t {
  kNone,       // none, now or then
  kSame,       // one, now and then
  kAdded,      // one that is new
  kTakenOut,   // none now and one then
  kTaken,      // none, now or then, and one before that
  kUnguarded,  // none now, and a cache of v0.3.0 that says none
  kOld         // none now, and a cache of v0.3.0 with the row of one
};
inline constexpr char kName = 'm';

// The one name that the recovery is said to make unknown, and its directory.
inline constexpr InodeId kLostNameIn = 1;
inline constexpr char kLostName = 'l';

// How this start's mount of the source maps ids, and what
// cache_state.source_id_map has of the last start's.
enum class Ids : uint8_t {
  kPlain,       // not at all, and so did the last one
  kSame,        // by the mapping that is recorded
  kOther,       // as recorded, but what it does not map is shown otherwise
  kOtherMap,    // by another one, with what it does not map shown the same
  kUnrecorded,  // not at all, with a cache that does not say, as of v0.3.0
  kNotShown     // the kernel does not show it, now or then
};
// The ids shown for what it does not map.
inline constexpr uint32_t kUnmappedUid = 65534;
inline constexpr uint32_t kUnmappedGid = 65533;
// Whether that record is this start's, another one or none.
enum class IdsRecord : uint8_t { kNone, kThis, kAnother };

struct StartDatabase {
  std::array<StartRow, kStartRows> rows;
  // cache_state.clean_shutdown.
  bool clean = false;
  LastSeen boot = LastSeen::kNone;
  LastSeen mount = LastSeen::kNone;
  // Whether held_mounts has the row of an earlier run's connection.
  bool held_mount = false;
  // Whether closed_mountpoints is this start's.
  bool names_recorded = false;
  IdsRecord ids = IdsRecord::kThis;
  // cache_state.unnamed_rows.
  bool unnamed_rows = false;
  // cache_state.sync_owed.
  bool sync_owed = false;
  // Whether cache_state.made_on_boot is there. Then what the last run's mount
  // showed may be a change that the disk never got.
  bool made_on_boot = false;
};

struct StartGhost {
  std::array<StartObject, kStartRows> objects;
  StartDatabase db;
  // The commits: whether the last outermost one was durable (kSync).
  bool durable = false;
  // Of the start's beginning: whether the last run had stopped cleanly, whether
  // it was of another boot, and whether of this one and this mount.
  bool clean_before = false;
  bool rebooted_before = false;
  bool same_instance_before = false;
  // Whether it was made on a boot or a mount that this one is not.
  bool doubted_before = false;
  // And whether its record vouched for the mapping of ids.
  bool ids_vouched_before = false;
  Names names = Names::kNone;
  Ids ids = Ids::kPlain;
  // Whether every owner was forgotten.
  bool ids_forgotten = false;
  // Whether the cache's mark (dcfs/cache_mark.h) is there. Without it a file
  // may have been read with no record of it. And whether what is known of every
  // file was forgotten.
  bool mark_there = true;
  bool files_forgotten = false;
  // Whether the source is read-only.
  bool read_only = false;
  // What the recovery and the names of dcfs.mountpoints did: whether the
  // recovery has begun, whether the backing filesystem was synced, and whether
  // what may be below a name was forgotten, or need not be.
  bool recovered = false;
  // Whether the names that it makes unknown were read, and for one that finds a
  // connection of an earlier run alive.
  bool lost_names_read = false;
  bool lost_names_of_dead = false;
  bool synced = false;
  bool sides_told = false;
  // Or need not be: no row is in doubt.
  bool no_side_doubted = false;
  bool sides_forgotten = false;
  int transactions = 0;
  // Whether a statement's failure has ended the whole transaction.
  bool ended = false;
  // Whether any call failed, or answered less than it could.
  bool failed = false;
  // Whether one failed that is not the read of a file, of its row or of what a
  // hold copied, which says nothing of the database.
  bool database_failed = false;
  // Whether a read of an object's row failed.
  bool row_not_read = false;
  // Which objects were read by handle, and when a fill of them began.
  std::array<bool, kStartRows> read = {};
  bool fill_begun = false;
  // On NFS (start_late_stubs.cc): whether the objects that a killed run was
  // changing were noted, which of the two, and whether the rows of all that are
  // noted were found.
  bool late_noted = false;
  std::array<bool, kStartRows> noted_late = {};
  bool late_rows_found = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern StartGhost g_start __asm__("proof_start_ghost");

// Whether the database says that the machine rebooted since the last run.
bool Rebooted();

// Whether it says that the last run saw this mount, on this boot.
bool IsSameInstance();

// Whether it vouches that the last run's mount mapped ids as this one does. A
// mapping that is not shown is another's only on another mount.
bool AreIdsVouchedFor();

// The mapping of this start's mount (dcfs/mount_fds.h, SourceIdMap).
std::string_view MappingOfThis();

// The row and the object of `id`, which is one of kStartIds.
size_t StartIndex(InodeId id);

// What every start relies on finding, and so what each commit of this one must
// leave, since it may be the last before a crash:
// - the attributes of a held object are unknown;
// - what is cached and is not what the backing filesystem has is owed: a dirty
//   row says so that the next start will recover, so none that is carried or
//   that a clean shutdown makes it trust, or made_on_boot and another mount do;
// - if ids are cached by another mapping, the record of the last one does not
//   say that it is this start's;
// - whatever a power cut may undo is owed: by a dirty row, or by the hold it
//   came through.
void CheckNothingOwedIsLost();
// The same as an assumption, of what the last run left.
void AssumeNothingOwedIsLost();

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_PROOF_ONLY_START_GHOST_H_
