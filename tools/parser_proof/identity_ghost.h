// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of the calls that reach an object by its row
// (identity_stubs.cc) keep for their harnesses, beside the names' model
// (names_ghost.h): what tells one object from another, and what a handle
// reaches once its own object is gone.
//
// The objects are one way up: the object at kSource has the name "a" in the
// directory at kOldDirectory, which has "b" in the one at kNewDirectory, which
// has "c" in the root. An object is there while it has a link.
#ifndef TOOLS_PARSER_PROOF_IDENTITY_GHOST_H_
#define TOOLS_PARSER_PROOF_IDENTITY_GHOST_H_

#include <array>
#include <cstddef>
#include <cstdint>

#include "bedrock/fd.h"
#include "tools/parser_proof/names_ghost.h"

namespace dcfs {

// The ways up, lowest first, by their place in Names::objects. The root is no
// place there.
inline constexpr size_t kLevels = 3;
inline constexpr std::array<size_t, kLevels> kWayUp = {kSource, kOldDirectory,
                                                       kNewDirectory};
inline constexpr std::array<char, kLevels> kTexts = {'a', 'b', 'c'};
inline constexpr size_t kRoot = kLevels;

// What tells an object from another with the same handle: an inode number, a
// generation (0: the file system has none, or does not tell it), and a birth
// time (which it may not report).
struct Identity {
  uint64_t ino = 0;
  uint32_t gen = 0;
  bool btime_known = false;
  int64_t btime_seconds = 0;
  uint32_t btime_nanoseconds = 0;
};

// One level of the way up.
struct Level {
  // What its row says.
  Identity row;
  // What its handle reaches once its own object is gone: another, or, if it is
  // not reissued, that object still, which something has open. The same all the
  // time that a request takes.
  bool reissued = false;
  Identity another;
  // Whether the cache has its name (Names::db has no third).
  bool named = false;
};

struct Identities {
  std::array<Level, kLevels> levels;
  // The level that is opened, or kRoot: what is below it is not asked about.
  size_t lowest = 0;
  // Whether the root's attributes are taken for current.
  bool root_known = false;
  // The levels below this one, from the one that is opened up, answer a bare
  // ESTALE: to the open by the handle, or to a read of what that reached. This
  // one does not. Each number is a run apart, for crux: how far dcfs goes up is
  // then known to it.
  size_t stale = 0;
  // Whether that one is found to be replaced: its handle reaches another,
  // which is told from its own. Runs apart too.
  bool replaced = false;
  // Whether dcfs opens by the name first (the root has none).
  bool by_name = false;
  // The levels that the way up asked about, and the root.
  std::array<bool, kLevels + 1> asked = {};
  // Whether dcfs has the client ask again for the names of each directory on
  // the way up, and which it had, the root too.
  bool asks_again = false;
  std::array<bool, kLevels + 1> asked_again = {};
  // Whether a row went, or its attributes are unknown.
  bool a_row_changed = false;
  // The snapshot of a fill.
  uint64_t snapshot = 0;
  // Whether an object was opened since.
  bool opened = false;
  // Whether what is opened answered a bare ESTALE.
  bool said_stale = false;
  // Whether a statement failed.
  bool failed = false;
  // Whether an error says that the object may be gone (MayBeGone).
  bool said_may_be_gone = false;
  // Whether one says that it is of a stale handle (OfAStaleHandle).
  bool said_of_a_stale_handle = false;
  // Whether the names that the cache lost were asked for.
  bool asked_for_lost_names = false;
  // Whether that ended for a signal that ends the program.
  bool caller_killed = false;
  // The number of the descriptor that a symlink's target was read through.
  int read_through = 0;
};
extern Identities g_identities __asm__("proof_identities_ghost");

// What a descriptor is of: what the handle of a level reaches (or the root), or
// something that only a name leads to. Not in the number whether the first is
// the level's own object (ReachesAnother): crux has to know the number.
enum class Reaches { kByHandle, kByNameAlone };
inline constexpr int kFirstDescriptor = 100;
inline constexpr int kDescriptorsOfAKind = 10;
constexpr int DescriptorOf(size_t level, Reaches what) {
  return kFirstDescriptor + (static_cast<int>(what) * kDescriptorsOfAKind) +
         static_cast<int>(level);
}

// The number that a stub gave the descriptor.
int NumberOf(const FileDescriptor &fd);

// Whether the backing filesystem tells `another` from the object of `row`.
constexpr bool ToldApart(const Identity &row, const Identity &another) {
  if (row.ino != another.ino) return true;
  if (row.gen != 0 && another.gen != 0 && row.gen != another.gen) return true;
  return row.btime_known && another.btime_known &&
         (row.btime_seconds != another.btime_seconds ||
          row.btime_nanoseconds != another.btime_nanoseconds);
}

// Whether the object of a level, or the root, is there.
inline bool IsThere(size_t level) {
  return level == kRoot || g_names.objects[kWayUp[level]].links != 0;
}
// Whether its handle reaches another.
inline bool ReachesAnother(size_t level) {
  return !IsThere(level) && g_identities.levels[level].reissued;
}

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_IDENTITY_GHOST_H_
