// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the proof of a listing (proof_only/harness_listing.cc) and its stubs
// (proof_only/listing_stubs.cc) share: a directory of at most two names, on the
// backing and in the cache, the call that fails, and what was replied.
#ifndef TOOLS_PARSER_PROOF_LISTING_GHOST_H_
#define TOOLS_PARSER_PROOF_LISTING_GHOST_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "absl/base/nullability.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/open_files.h"

namespace dcfs {

// chosen: an entry before and one behind another are all that a listing tells
// apart.
inline constexpr size_t kListedNames = 2;
inline constexpr std::array<std::string_view, kListedNames> kNamesThere = {"a",
                                                                           "b"};
// chosen: any objects with a row.
inline constexpr InodeId kListedDirectory = 7;
// chosen: another than the directory's.
inline constexpr InodeId kListedUp = 5;
// chosen: above both directories, and each name's is the next.
inline constexpr InodeId kFirstListedChild = 11;
// chosen: an object's inode number on the backing is not its nodeid.
inline constexpr uint64_t kNumbersFrom = 100;

// The bytes that an entry of a name of one or two bytes takes in the reply of a
// READDIR (<linux/fuse.h>, FUSE_DIRENT_SIZE).
inline constexpr size_t kShortEntry = 32;
// ... and of a READDIRPLUS (<linux/fuse.h>, FUSE_DIRENTPLUS_SIZE).
inline constexpr size_t kShortEntryPlus = 160;

// What the cache's row says of a name.
enum class NameRow : uint8_t {
  kNone,
  kKnown,
  // Known, with the attributes of its object.
  kKnownWell,
  // The directory's listing had it: nobody looked at its object.
  kListed,
  kUnknown,
};

// What the database says of the directory and of each name.
struct ListingDatabase {
  // The directory has its row.
  bool has_directory = true;
  bool complete = false;
  // The attributes of the directory and its parent are known.
  bool knows_directories = false;
  int64_t epoch = 1;
  std::array<NameRow, kListedNames> rows = {};
};

// How a call fails.
enum class Failure : uint8_t {
  // An error of the cache's database: one of SQLite's codes, or the EIO or the
  // ENOMEM that dcfs gives it (AnyDatabaseError of io_ghost.h has them all, in
  // one status, which costs crux too much here).
  kCache,
  kCacheErrno,
  // The backing filesystem's error, for which a listing goes on by the names.
  kBacking,
  // One of dcfs's own (it has no memory, or no descriptor).
  kOwn,
  // An interrupt.
  kInterrupt,
  // The object is gone.
  kGone,
};

// What comes after the call that fails.
enum class After : uint8_t {
  kNothing,
  // The names cannot be read either: none, all but the last, or those before
  // the dots alone.
  kUnreadable,
  kCutShort,
  kCutBeforeDots,
  // The directory is gone.
  kDirectoryGone,
  // The object that the call was of is gone, and its name with it.
  kNameGone,
  // It is gone, and its name leads to a new one.
  kReplaced,
};

struct ListingGhost {
  // The world: the names that the backing has, the cache's database, and
  // whether a reading of the directory comes to its end at once, or one name a
  // time.
  std::array<bool, kListedNames> there = {};
  ListingDatabase db;
  bool in_parts = false;
  // An earlier request read a part of the names, and its place waits.
  bool waits = false;
  // The directory changed behind dcfs, which the next look at a name finds.
  bool changed_behind = false;
  // Another request changes the directory during each look at its names.
  bool changes_meanwhile = false;
  // Another request begins to read its names while the first ones are looked
  // at, which makes each that has a row unknown (RecordParts).
  bool read_anew_meanwhile = false;
  // The cache cannot record that a name is gone: its row stays unknown.
  bool keeps_gone_unknown = false;
  InodeId directory = kListedDirectory;
  // The cache knows its parent.
  bool has_parent = true;
  // Which call fails (from 1; 0: none), how, and what comes then.
  int failing_call = 0;
  Failure failure = Failure::kCache;
  After after = After::kNothing;
  // The kernel's open of the directory, if there is one.
  OpenDirectory *absl_nullable open = nullptr;

  // What happened: how many calls there were that may fail; whether the one
  // did; the errno of the last that failed.
  // (Calls that can fail that way.)
  int calls = 0;
  bool failed = false;
  int error = 0;
  bool interrupted_with_entries = false;
  // An object whose row is gone (0: none).
  InodeId gone = 0;
  bool name_was_gone = false;
  // Names were read alone, with those, and how the reading ended.
  bool read_alone = false;
  std::array<bool, kListedNames> read = {};
  int read_error = 0;
  // It ended before the dots.
  bool dots_unread = false;
  // The names that a reply may have: there, or known to the cache.
  std::array<bool, kListedNames> may_be_given = {};
  // Of which names an entry was made, with the object's attributes.
  std::array<bool, kListedNames> made = {};
  // Whether an object was read after a failure of the backing's.
  bool read_after_failure = false;

  // The reply: how many bytes it has room for, which names it has, in their
  // order, and the dots.
  size_t room = 0;
  int replies = 0;
  bool reply_failed = false;
  bool dot = false;
  bool dot_dot = false;
  std::array<bool, kListedNames> given = {};
  bool out_of_order = false;
  // How many of them are entries, and how many lookups were counted.
  int entries = 0;
  int counted = 0;
  int stamped = 0;
  // The open directory's, as the request has them.
  uint32_t flags = 0;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern ListingGhost g_listing __asm__("proof_listing");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_LISTING_GHOST_H_
