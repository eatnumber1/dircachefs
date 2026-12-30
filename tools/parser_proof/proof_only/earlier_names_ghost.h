// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of a start's look for the names of earlier runs
// (earlier_names_stubs.cc) keep for their harness: two directories on an NFS
// server, what is noted of them, and what was asked of each.
#ifndef TOOLS_PARSER_PROOF_PROOF_ONLY_EARLIER_NAMES_GHOST_H_
#define TOOLS_PARSER_PROOF_PROOF_ONLY_EARLIER_NAMES_GHOST_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "dcfs/file_handle.h"
#include "dcfs/metadata_cache.h"

namespace dcfs {

// What a directory has beside a program's file.
enum class Has : uint8_t {
  kNothing,
  kHidden,    // a hidden name
  kLookalike  // a name that begins as one does, and is a program's
};

inline constexpr size_t kEarlierDirectories = 2;
// Their nodeids. Chosen: any that differ.
inline constexpr std::array<InodeId, kEarlierDirectories> kEarlierIds = {3, 7};

// (Longer than a string that is kept in place.)
inline constexpr std::string_view kProgramsName = "the-file-of-a-program-here";
inline constexpr std::string_view kDcfsName = ".dcfs-removed-by-an-earlier-run";
inline constexpr std::string_view kClientsName = ".nfs000000000000000a00000001";
inline constexpr std::string_view kTakenName = "a-name-that-dcfs-took-away";
// The inode number of the first hidden file; the second has the next. Chosen.
inline constexpr uint64_t kHiddenIno = 40;

struct EarlierDirectory {
  Has has = Has::kNothing;
  // Whether it was removed. The NFS client may not know that until it asks.
  bool gone = false;
  // Whether a note of it is left.
  bool noted = false;
  // Whether it was opened by the handle of its note, how often, and whether it
  // was said to be gone since.
  bool found = false;
  int looks = 0;
  bool told_gone = false;
  // Whether the client has asked the server for its names again, how many parts
  // of them were read since, and whether that was all.
  bool asked_again = false;
  int parts = 0;
  bool all_read = false;
  // Whether its hidden name is known, and marked, and kept for a run that may
  // live.
  bool known = false;
  bool marked = false;
  bool prior = false;

  // Of the search for the NFS client's names: whether it is suspect, whether a
  // population has recorded all its names since, whether the unknown ones were
  // asked for, and the client's among them; and whether that one was gone.
  bool suspect = false;
  int populations = 0;
  bool whole = false;
  bool unknown_listed = false;
  bool clients_asked = false;
  bool clients_gone = false;
};

// A note, and a directory with a mark. The harness fixes both lists, whose
// lengths crux needs.
struct EarlierNote {
  size_t directory = 0;
  bool this_boot = false;
};
struct EarlierDirty {
  size_t directory = 0;
  DirtyReason reason = DirtyReason::kMutation;
};

// (Longer than a string that is kept in place.)
inline constexpr std::string_view kThisBoot = "the-boot-that-the-start-is-on";
inline constexpr std::string_view kAnotherBoot =
    "a-boot-that-was-before-this-one";

struct EarlierGhost {
  std::span<const EarlierNote> notes;
  std::span<const EarlierDirty> dirty;
  std::array<EarlierDirectory, kEarlierDirectories> directories;
  // Whether a run before this one took a name and has not given it back, and
  // whether that is settled.
  bool taken = false;
  bool settled = false;
  // Whether a directory's names cannot be read.
  bool unreadable = false;
  bool on_this_boot = false;
  bool in_transaction = false;
  // Whether anything failed that the start cannot do without.
  bool failed = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern EarlierGhost g_earlier __asm__("proof_earlier_ghost");

// The handle of the directory at `place` in EarlierGhost::directories.
FileHandle HandleOfPlace(size_t place);

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_PROOF_ONLY_EARLIER_NAMES_GHOST_H_
