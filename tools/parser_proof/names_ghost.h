// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of the calls of a request that changes names (names_stubs.cc)
// keep for its harness: two names in one or two directories and the objects
// that they lead to, as the backing filesystem has them and as the cache's
// database says. A removal is of the first name, and of the object at
// kDestination.
#ifndef TOOLS_PARSER_PROOF_NAMES_GHOST_H_
#define TOOLS_PARSER_PROOF_NAMES_GHOST_H_

#include <array>
#include <cstddef>
#include <cstdint>

#include "absl/status/status.h"
#include "dcfs/metadata_cache.h"
#include "fusewire/kernel_cache.h"

namespace dcfs {

// The objects, by their place in Names::objects, and their ids.
inline constexpr size_t kOldDirectory = 0;
inline constexpr size_t kNewDirectory = 1;
inline constexpr size_t kSource = 2;
inline constexpr size_t kDestination = 3;
inline constexpr size_t kObjects = 4;
inline constexpr size_t kNames = 2;
inline constexpr std::array<InodeId, kObjects> kIds = {3, 4, 7, 8};
// The object of a whiteout, or of a name that nobody has looked at.
inline constexpr InodeId kUnseen = 99;

// An object: what the backing filesystem has, what dcfs has of it in memory,
// and whether the kernel's attributes of it were dropped.
struct Object {
  bool is_dir = false;
  uint64_t links = 1;
  bool changed = false;
  // Whether this mutation alone changes it (Mutation::Owns).
  bool owned = false;
  bool dirty = false;
  bool dropped = false;
  // Its row went because its handle reached nothing, or another object
  // (dcfs/backing.cc, ForgetStale), which says nothing of its links.
  bool forgotten = false;
  bool open = false;
  // Whether the kernel may store to it with no request (MayStoreUnseen).
  bool unseen = false;
  bool counted = false;
  bool held = false;
  bool hold_refused = false;
  bool kept = false;
  // Whether one of its times is no time. Whether phase 3 could not read it, or
  // read such a time; and the links that its row counted when the syscall was
  // made.
  bool no_times = false;
  // Whether phase 3's read of it fails.
  bool unreadable = false;
  bool unread = false;
  uint64_t counted_links = 0;
};

// What the database says of an object, and of a name.
struct Row {
  bool present = true;
  bool known = false;
  // Whether read after the syscall.
  bool fresh = false;
  uint64_t links = 1;
};
struct Dentry {
  LookupResult::Kind kind = LookupResult::Kind::kUnknown;
  InodeId id = 0;
};
struct NamesDatabase {
  std::array<Row, kObjects> rows;
  std::array<Dentry, kNames> dentries;
};

struct Names {
  std::array<Object, kObjects> objects;
  // What the old name and the new one hold: an id, or 0 for nothing.
  std::array<InodeId, kNames> holds = {};
  // The directory of each, a place in `objects`.
  std::array<size_t, kNames> directory = {kOldDirectory, kNewDirectory};
  uint32_t flags = 0;
  bool renames_held = false;
  // Whether the request is of the first name alone, a removal.
  bool one_name = false;
  // Whether the request ends at a lookup: of a name that holds nothing or that
  // dcfs refuses, or of one that fails. In a run apart, for crux: the others
  // then have ids that it knows.
  bool ends_at_a_lookup = false;
  // Whether the syscall fails, if it is made, and whether it changed all
  // though it says so: runs apart too.
  bool fails = false;
  bool changes_though_it_fails = false;
  // Whether one of the directories cannot be opened for it: a run apart too.
  bool not_opened = false;

  NamesDatabase db;
  int transactions = 0;
  bool ended = false;
  // Whether a statement or a transaction failed.
  bool failed = false;
  bool in_flight = false;
  // Whether the syscall was made, and whether it said OK.
  bool asked = false;
  bool done = false;
  bool replied = false;
  int errnum = 0;
};
extern Names g_names __asm__("proof_names_ghost");

// The kernel's cache, whose attributes of an object a request drops.
class NamesKernel final : public KernelCache {
 public:
  absl::Status DropAttributes(uint64_t ino) override;
};

// What a stop or a power cut may find at any moment.
void CheckTheNamesAreTrue();

// The place of `id` in `objects`; kObjects if it is none of them.
constexpr size_t PlaceOf(InodeId id) {
  size_t place = kObjects;
  for (size_t at = 0; at < kObjects; ++at) {
    if (kIds[at] == id) place = at;
  }
  return place;
}

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_NAMES_GHOST_H_
