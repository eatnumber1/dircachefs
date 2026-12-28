// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of the calls of a whole LOOKUP (lookup_stubs.cc) keep for its
// harness: the directory, what the name leads to, which call fails, and what
// was asked, replied and counted.
#ifndef TOOLS_PARSER_PROOF_LOOKUP_GHOST_H_
#define TOOLS_PARSER_PROOF_LOOKUP_GHOST_H_

#include <sys/stat.h>
#include <sys/types.h>

#include <cstdint>
#include <string_view>

#include "dcfs/metadata_cache.h"

namespace dcfs {

// The directory above the one that is asked, and what the name leads to.
// chosen: objects that no other of the proof is.
inline constexpr InodeId kLookupUp = 21;
// chosen: as kLookupUp.
inline constexpr InodeId kLookupChild = 22;
// chosen: as kLookupUp, of a boundary's stub.
inline constexpr InodeId kLookupChildStub = -22;

// The calls that can fail, each with the ghost's errno unless it says more.
enum class LookupStep : uint64_t {
  kNone,
  // Of the directory's or the stub's row: there is none, or it cannot be read.
  kNoRow,
  kRow,
  // An object with no row, that a handle leads to, is recorded.
  kRecordObject,
  kSubvolume,
  kSubvolumeParent,
  kParent,
  // Whether the caller may walk through the directory.
  kAsk,
  kResolve,
  kNote,
  // The attributes that the reply has.
  kEntry,
  kReply,
};

struct LookupGhost {
  // The world: the call that fails, and its errno; the directory and the name;
  // whether its row is missing; what the name leads to.
  LookupStep failing = LookupStep::kNone;
  int error = 0;
  InodeId directory = 0;
  std::string_view name;
  bool absent_row = false;
  LookupResult found;
  // Whether the kernel holds what the name leads to, and the name cannot be
  // resolved for the answer to a caller who may not walk.
  bool held = false;
  bool unresolved = false;
  // Whether the kernel searches the directory as its server does; and what
  // makes a name one that the kernel is to ask for each time.
  bool searches = false;
  bool never_recorded = false;
  bool of_client = false;
  // The attributes of the answer's object, and those of its row, which may
  // have no times, may be missing, or may be one that cannot be read.
  uint64_t mode = 0;
  uint64_t number = 0;
  struct stat row = {};
  uint32_t generation = 0;
  bool row_times = false;
  LookupStep row_failing = LookupStep::kNone;
  // Whether an ESTALE says that the object may be gone.
  bool may_be_gone = false;

  // What happened: how often the caller's right was asked, whose entry was
  // read, whether the name was noted, and by which reply it was answered.
  int asked = 0;
  InodeId entry_of = 0;
  bool by_subvolume = false;
  bool noted = false;
  int replies = 0;
  bool refused = false;
  int errnum = 0;
  bool negative = false;
  InodeId told = 0;
  uint64_t told_generation = 0;
  struct stat told_attr = {};
  bool name_for_no_time = false;
  bool name_for_ever = false;
  bool attr_for_no_time = false;
  bool attr_for_ever = false;
  int counted = 0;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern LookupGhost g_lookup __asm__("proof_lookup");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_LOOKUP_GHOST_H_
