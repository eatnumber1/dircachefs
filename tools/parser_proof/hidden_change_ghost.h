// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of the calls of a change of hidden names
// (hidden_change_stubs.cc) keep for its harness (harness_hidden_change.cc): two
// hidden names in one directory on an NFS server, and how far the change is.
#ifndef TOOLS_PARSER_PROOF_HIDDEN_CHANGE_GHOST_H_
#define TOOLS_PARSER_PROOF_HIDDEN_CHANGE_GHOST_H_

#include <array>
#include <cstdint>
#include <string_view>

#include "dcfs/metadata_cache.h"

namespace dcfs {

// The directory of the names. Chosen, as each number here: any that tells it
// from the others.
inline constexpr InodeId kNamesDirectory = 3;
// The directory that names move to when theirs is to be removed. Chosen.
inline constexpr InodeId kOtherDirectory = 4;

// The names, as long as real ones, which a string keeps on the heap: crux does
// not follow one that is moved with bytes in it that nobody wrote.
inline constexpr std::string_view kFirstName =
    "a-hidden-name-of-a-removed-file";
inline constexpr std::string_view kSecondName =
    "the-other-one-of-another-such-file";

// Their files' inode numbers and nodeids. Chosen, each.
inline constexpr uint64_t kFirstIno = 70;
// Chosen.
inline constexpr uint64_t kSecondIno = 80;
// Chosen.
inline constexpr InodeId kFirstFile = 7;
// Chosen.
inline constexpr InodeId kSecondFile = 8;

struct HiddenOne {
  std::string_view name;
  // Its file, and whether that has a row.
  uint64_t ino = 0;
  InodeId file = 0;
  bool has_row = false;
  // Whether the name is there and known, whether a program needs the file, and
  // whether the name waits to be removed.
  bool known = false;
  bool needed = false;
  bool waits = false;
  // Whether a run before this one made it, whose programs may have the file.
  bool prior = false;
  // Whether it was asked if the file has a name that programs are told of.
  bool looked_up = false;
  // What was done with it, as dcfs was told. The server may have done either
  // though it said an error.
  bool removed = false;
  bool moved = false;
};

struct HiddenChangeGhost {
  std::array<HiddenOne, 2> names = {
      {{.name = kFirstName, .ino = kFirstIno, .file = kFirstFile},
       {.name = kSecondName, .ino = kSecondIno, .file = kSecondFile}}};
  // Whether a name that dcfs took from a file is a file's again.
  bool settled = false;
  // The number of the file whose name changes now, 0 between changes, and
  // whether the change is one of the names' directory too.
  uint64_t changing = 0;
  // What the run is of: whether the directory of the names is emptied for its
  // removal, whose mutation has both directories, and where a name moves to.
  bool empties = false;
  InodeId moves_to = kNamesDirectory;
  bool changes_directory = false;
  // Whether the server was asked for a change since that began.
  bool asked = false;
  // Whether anything was asked of it at all.
  bool ever_asked = false;
  // Whether the kernel dropped the attributes of the directories, since the
  // start, and of the file, since its change began.
  bool dropped_directory = false;
  bool dropped_other = false;
  bool dropped_file = false;
  // Whether the directories' modification times are kept.
  bool time_kept = false;
  bool other_time_kept = false;
  // Whether dcfs asked, after its last call on the server, if the client made a
  // name of its own; whether it may have in this change, and what is then done.
  bool client_asked = false;
  bool client_made = false;
  bool suspect = false;
  bool listed_again = false;
  bool reading_dropped = false;
  // Whether a program's name is in the directory too.
  bool has_other_name = false;
  // What the run is of: whether dcfs stops; and whether then dcfs has closed
  // what it had open, whether a directory got its modification time back since
  // the last change, and whether the notes of the names are gone.
  bool stops = false;
  bool closed = false;
  bool time_given_back = false;
  bool notes_forgotten = false;
  // Whether a step failed.
  bool failed = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern HiddenChangeGhost g_change __asm__("proof_hidden_change_ghost");

// The one of the names whose file has the number `ino`.
HiddenOne &HiddenOf(uint64_t ino);

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_HIDDEN_CHANGE_GHOST_H_
