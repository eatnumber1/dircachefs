// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of the calls of a removal (removal_stubs.cc) keep for its
// harness: what the backing filesystem has, what the cache's database says of
// it, and how far the request is.
#ifndef TOOLS_PARSER_PROOF_REMOVAL_GHOST_H_
#define TOOLS_PARSER_PROOF_REMOVAL_GHOST_H_

#include <cstdint>

#include "dcfs/metadata_cache.h"

namespace dcfs {

// The name and the two objects, as the backing filesystem has them.
struct Backing {
  bool name = false;
  uint64_t links = 0;
  // Whether the removal's syscall was made, and whether it said that it
  // removed the name. It may have changed something though it said an error.
  bool asked = false;
  bool removed = false;
  bool changed = false;
};

// The same, as the database says.
struct CachedAttrs {
  bool known = false;
  // Whether read after the syscall.
  bool fresh = false;
};
struct Database {
  LookupResult::Kind name = LookupResult::Kind::kUnknown;
  CachedAttrs parent;
  CachedAttrs child;
  bool parent_row = true;
  bool child_row = true;
  uint64_t child_links = 0;
  // Whether both objects are durably dirty.
  bool dirty = false;
};

// The two objects' ids.
inline constexpr InodeId kRemovedParent = 3;
inline constexpr InodeId kRemovedChild = 7;

// What the removal's syscall does, chosen before it is made: that its directory
// cannot be opened for it, or that it fails, and then whether it changed all
// though it says so.
struct UnlinkChoice {
  bool not_opened = false;
  bool fails = false;
  bool changes_though_it_fails = false;
};

struct RemovalGhost {
  InodeId parent = 0;
  InodeId child = 0;
  bool is_dir = false;
  Backing backing;
  UnlinkChoice unlink;
  Database db;
  int transactions = 0;
  // Whether a statement's failure has ended the whole transaction.
  bool ended = false;
  // Whether any call but the reply and the drops failed, or answered less than
  // it could.
  bool failed = false;
  // Whether the child's row went because its handle was found to reach nothing,
  // or another object (dcfs/backing.cc, ForgetStale), which says nothing of the
  // links.
  bool forgotten = false;
  // The mutation: in flight, and whether no other overlapped it, by object.
  bool in_flight = false;
  bool owns_parent = false;
  bool owns_child = false;
  // The reply, and the drops of the kernel's attributes.
  bool replied = false;
  int errnum = 0;
  bool dropped_parent = false;
  bool dropped_child = false;
  // What dcfs keeps of the child in memory: open, its nodeid held by the
  // kernel, a descriptor taken before the syscall (or refused), and the record
  // that serves a removed object to the kernel.
  bool open = false;
  bool counted = false;
  bool renames_held = false;
  bool held = false;
  bool hold_refused = false;
  bool kept = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern RemovalGhost g_removal __asm__("proof_removal_ghost");

// What a stop or a power cut may find at any moment: nothing in the database
// says other than what the backing filesystem has.
void CheckTheDatabaseIsTrue();

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_REMOVAL_GHOST_H_
