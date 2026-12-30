// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of a start's probe and re-read (probe_stubs.cc) keep for their
// harness: what StartRun left of the rows, what is true of their objects, and
// what was asked of each.
#ifndef TOOLS_PARSER_PROOF_PROOF_ONLY_PROBE_GHOST_H_
#define TOOLS_PARSER_PROOF_PROOF_ONLY_PROBE_GHOST_H_

#include <array>
#include <cstddef>
#include <cstdint>

#include "dcfs/metadata_cache.h"

namespace dcfs {

// Why a row is asked about: StartRun forgot all of it (`mutated`, of a
// directory whose names were all known too), or its attributes (`accessed`). Or
// it is not: nothing is owed of it.
enum class Owed : uint8_t { kNothing, kMutated, kListed, kAccessed };

// What the probe hears of a row, first of its handle.
enum class Reached : uint8_t {
  kObject,       // the object, with a link left
  kGone,         // the object, with none
  kAnother,      // another object, so its row goes
  kNothing,      // ESTALE, whether the object is gone or cannot be read
  kFailure,      // another error
  kNoRow,        // nothing: the row cannot be read
  kNothingNoRow  // ESTALE, and then the row cannot be read
};

// Where a directory is to dcfs.mountpoints: outside every name, or below one or
// not to be told (MountpointNames::Below).
enum class Side : uint8_t { kOutside, kBelow };

struct ProbeShape {
  Owed owed = Owed::kNothing;
  Reached reached = Reached::kObject;
  // Whether a connection of an earlier run may have it open.
  bool dead_held = false;
  Side side = Side::kOutside;
  // Of a directory that is not listed: whether the cache had a name in it,
  // which StartRun made unknown with the rest.
  bool known_name = false;
};

struct ProbeRow {
  bool there = true;
  // Whether what is cached is marked current.
  bool attrs_known = false;
  bool xattrs_known = false;
  bool listing_whole = false;
};

// A name in the root that StartRun made unknown: none, or one that a probe can
// read or not. (The root may be listed or not.)
enum class LostName : uint8_t { kNone, kReadable, kUnreadable };

inline constexpr size_t kProbeRows = 2;
inline constexpr std::array<InodeId, kProbeRows> kProbeIds = {3, 7};

struct ProbeDatabase {
  std::array<ProbeRow, kProbeRows> rows;
  // Whether the lost name is still unknown, and whether it is in a listing that
  // is complete.
  bool lost_name = false;
  bool lost_name_listed = false;
  // Whether that could not be read: then it is asked for as if it were.
  bool lost_name_doubted = false;
};

// What was asked of a row, whatever the answer.
struct ProbeAsked {
  // How often its row was read.
  int row_reads = 0;
  // Its handle, which reached it with a link left.
  bool found = false;
  // Its row, which could not be deleted.
  bool row_stuck = false;
  // Where it is to dcfs.mountpoints, and whether it counts as below a name.
  bool side = false;
  bool below = false;
  bool attrs = false;
  bool xattrs = false;
  bool listing = false;
  // Its known name (ProbeShape::known_name), or it could not be told that it
  // has one.
  bool name = false;
};

struct ProbeGhost {
  std::array<ProbeShape, kProbeRows> shapes;
  std::array<ProbeAsked, kProbeRows> asked;
  ProbeDatabase db;
  LostName name = LostName::kNone;
  // Whether the source is read-only.
  bool read_only = false;
  int transactions = 0;
  bool ended = false;
  // How far the start is.
  bool started = false;
  bool has_root = false;
  bool last_run_died = false;
  bool each_object = false;
  bool directories_marked = false;
  // Whether the lost name could not be read, and whether the backing filesystem
  // was asked for anything.
  bool names_unread = false;
  bool backing_asked = false;
  // On NFS (probe_names_stubs.cc): whether the run was noted, and the names
  // that earlier ones left were found.
  bool run_noted = false;
  bool names_found = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern ProbeGhost g_probe __asm__("proof_probe_ghost");

// Whether the probe asks about the row, and whether its handle says ESTALE.
bool IsProbed(const ProbeShape &shape);
bool IsStale(const ProbeShape &shape);
bool IsMutated(Owed owed);

// The row and the object of `id`, which is one of kProbeIds.
size_t ProbeIndex(InodeId id);

// Whether nothing says that the object is gone.
bool MayBeThere(const ProbeShape &shape);

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_PROOF_ONLY_PROBE_GHOST_H_
