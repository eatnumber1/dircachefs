// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_LIFETIME_H_
#define DCFS_LIFETIME_H_

// The vocabulary of a nodeid's lifetime (formal/lifetime.tla): what dcfs
// keeps for a nodeid and the steps that change it. Apart from the protocol
// events (protocol_events.h), which report those steps, so that code that
// decides them, and the trace lines' text (dcfs/testonly/life_lines.h),
// depend on none of the events' dependencies.

#include <cstdint>
#include <optional>

namespace dcfs {

// An InodeId (not included here: metadata_cache.h includes context.h,
// which includes protocol_events.h, which includes this file).
using Ino = int64_t;

// What dcfs keeps for a nodeid, as a step of its lifetime left it. For the
// lifetime model (formal/lifetime.tla).
struct Lifetime {
  enum class Written { kNo, kNoFd, kHeld };
  uint64_t lookups = 0;  // the kernel's lookups dcfs counted (lookups_)
  bool removed = false;  // a removed record answers for it (removed_)
  Written written = Written::kNo;  // written_: no entry, one without or
                                   // with a held descriptor
  int refs = 0;                    // its open files (BackingFile::refs)
  // The generation that the removed record answers with; nullopt: no record.
  std::optional<uint32_t> removed_generation = std::nullopt;
};

// A step of a nodeid's lifetime (ProtocolEvents::LifetimeChanged).
enum class LifetimeStep {
  kLookup,    // an entry reply handed it out (arg: unused)
  kCreated,   // a CREATE made it, open (arg: 1 if the open may write)
  kTmpfile,   // a TMPFILE made it, open for writing
  kOpened,    // an OPEN of it succeeded (arg: 1 if it may write)
  kReleased,  // a RELEASE of an open of it ended (arg: 1 if it could write)
  kForgot,    // a FORGET of it (arg: its nlookup)
  kForgotInBatch,  // an entry of a FORGET_MULTI (arg: its nlookup)
  kRemoved,        // phase 3 of an unlink, rmdir or rename that removed one of
                   // its names ended (arg: 1 if HoldForRemoval held it)
  kProbed,         // a start probed its recovered row by handle
                   // (Startup; arg: 1 if the row went)
};

}  // namespace dcfs

#endif  // DCFS_LIFETIME_H_
