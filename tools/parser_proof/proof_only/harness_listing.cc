// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A whole READDIR, or, with PLUS, a READDIRPLUS (dcfs/dir_cache_fs_lookup.cc,
// as it is, with dcfs/listing_part.cc), of a directory with at most two names.
//
// Proved, whatever one call fails, whatever its errno, and whatever of the
// directory the cache knows:
// - A request is refused only if a call failed, with that call's errno. (If the
//   directory is found gone: with it, ENOENT or ESTALE.) Where another request
//   changed the directory while its names were looked at, that is EAGAIN.
// - A failure of the backing filesystem's to read an object is no refusal: the
//   names are read alone (getdents64), and the reply has them. It is refused
//   only if that reading fails too, or the directory is gone.
// - No object is read once such a read has failed for this open.
// - Nor is a name whose object is gone a reason: the reply is without it, or
//   has what the name leads to now.
// - An interrupt after the first entry ends the reply there, with the entries
//   before it. (An EINTR of the backing's own from the open of the directory,
//   before the unknown names are looked at, is told instead, and the known
//   names before them wait for the next request.) A reading of the names that
//   ends with an error is answered with the names before it, and with the error
//   only when none is left.
// - "." and ".." are left out only if such a reading ended before it had them.
// - A reply gives each name once, in the order of the rows, from where the
//   request goes on, passes over none that is there, and says where the next
//   goes on. It is empty only if no name is left. So too where another request
//   begins to read the names meanwhile, which makes them unknown again, and
//   where the cache cannot record that a name is gone.
// - It has the number and the type of each object, fits the room that the
//   kernel gave, and with PLUS says what object a name leads to only if that
//   object's attributes were had for this reply.
// - The access time is stamped once, by the open flags of the request, and a
//   lookup is counted for each entry that the kernel links, once the reply is
//   sent.
//
// A run is of directories with one name or none (ONE_NAME) or with two, and of
// one kind of failure (FAILURE) at every call in turn, with what comes after it
// (AFTERS); of all the offsets that a request may go on from, or of some
// (FROMS); and of an open that an earlier request left as BEFORE says.
//
// Not covered: a directory that is never recorded (ReaddirBelow), one on the
// boundary or in mountpoints=, a name of either kind in the directory, and a
// walk for a file handle (ReaddirOfWalk); more than two names, so not the most
// that a request probes (NextStep's kProbesOfOneRequest); a reading alone that
// has two names, as absl's table has one entry here (small_table_stub.cc), so
// one of a directory with two is always cut short after the first; a second
// failure but that of the reading alone; the hidden names of a source on NFS;
// the times and timeouts of the entries; and what the listing records, of which
// the calls below it have their own tests. Each stub says what its function
// promises (listing_stubs.cc); none is proved here.

#include <asm-generic/errno.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>

#include "absl/status/status.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/open_files.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/listing_ghost.h"
#include "tools/parser_proof/xattr_read_request.h"

namespace dcfs {
namespace {

// A run of all the offsets, or of some.
#ifdef FROMS
constexpr auto kFroms = std::to_array<off_t>({FROMS});
#else
// chosen: each offset that a reply of these entries gives, but the last.
constexpr auto kFroms = std::to_array<off_t>({0, 1, 2, 3});
#endif

#ifdef PLUS
constexpr bool kPlus = true;
constexpr size_t kEntry = kShortEntryPlus;
#else
constexpr bool kPlus = false;
constexpr size_t kEntry = kShortEntry;
#endif

#ifdef ROOM_FOR_ONE
constexpr bool kRoomForOne = true;
#else
constexpr bool kRoomForOne = false;
#endif

// chosen: the kernel's page, which has both names.
constexpr size_t kPage = 4096;
// The offset of the first name: the dots have 0 and 1.
constexpr off_t kFirstName = 2;

// How the kernel's open of the directory was left by the request before.
enum class Before : uint8_t {
  kNotOpen,
  kFresh,
  // A read failed, and no reading of the names is there.
  kFailed,
  // A read failed, and the names were read alone, to their end or not.
  kReadAlone,
  kReadShort,
  // It ended before the dots, with a name or with none.
  kReadBeforeDots,
  kReadNothing,
};

struct Case {
  ListingGhost world;
  off_t from = 0;
  Before before = Before::kFresh;
};

bool IsBehind(const Case &c, size_t name) {
  return static_cast<off_t>(name) + kFirstName >= c.from;
}
bool IsKnown(NameRow row) {
  return row == NameRow::kKnown || row == NameRow::kKnownWell ||
         row == NameRow::kListed;
}

// What the request before read of the names: to the end, or the first alone.
bool IsReadBefore(const Case &c, size_t name) {
  return c.world.there[name] && c.before != Before::kReadNothing &&
         (c.before == Before::kReadAlone || name == 0);
}
DirectoryReading ReadBefore(const Case &c) {
  DirectoryReading reading;
  if (c.before < Before::kReadBeforeDots) {
    reading.dot_dot = static_cast<uint64_t>(kListedUp) + kNumbersFrom;
  }
  for (size_t name = 0; name < kListedNames; ++name) {
    if (!IsReadBefore(c, name)) continue;
    BackingDirent dirent;
    dirent.name = std::string(kNamesThere[name]);
    dirent.ino = static_cast<uint64_t>(kFirstListedChild) + name + kNumbersFrom;
    dirent.type = S_IFREG;
    reading.names.emplace(dirent.name, dirent);
  }
  if (c.before >= Before::kReadShort) {
    reading.end = AnyErrno();
    Assume(IsReadFailure(reading.end));
  }
  return reading;
}

absl::Status Answer(const Case &c) {
  AssertMayWaitForDisk();
  Request state;
  AskedRequest asked(c.world.directory, /*caller=*/0);
  DirCacheFS &fs = asked.fs();
  OpenDirectory open = {.ino = c.world.directory};
  g_listing = c.world;
  g_listing.flags = Any32("flags");
  for (size_t name = 0; name < kListedNames; ++name) {
    g_listing.may_be_given[name] =
        c.world.there[name] || IsKnown(c.world.db.rows[name]);
  }
  if (c.before != Before::kNotOpen) g_listing.open = &open;
  open.read_failed = c.before > Before::kFresh;
  if (c.before > Before::kFailed) {
    open.reading = ReadBefore(c);
    for (size_t name = 0; name < kListedNames; ++name) {
      if (!IsReadBefore(c, name)) continue;
      g_listing.read[name] = true;
      // The reading gave it a row.
      NameRow &row = g_listing.db.rows[name];
      if (row == NameRow::kNone) row = NameRow::kUnknown;
    }
    g_listing.read_error = StatusToErrno(open.reading->end);
    g_listing.dots_unread = !open.reading->dot_dot.has_value();
  }
  return kPlus ? fs.Readdirplus(state, asked.request(), c.world.directory, 1,
                                c.world.room, c.from, g_listing.flags)
               : fs.Readdir(state, asked.request(), c.world.directory, 1,
                            c.world.room, c.from, g_listing.flags);
}

void CheckTold(const Case &c, const absl::Status &answer) {
#ifdef NEVER_REFUSED
  Check(false, "answer");
#elif defined(VACUITY_REFUSE)
  Check(false, "vacuity-refuse");
#endif
  int told = StatusToErrno(answer);
  Check(g_listing.failed || g_listing.read_error != 0, "refused-for-nothing");
  bool gone = !g_listing.db.has_directory && (told == ENOENT || told == ESTALE);
  bool cut = g_listing.read_error != 0 && told == g_listing.read_error;
  bool is_error = g_listing.failed && told == g_listing.error;
  Check(is_error || gone || cut, "another-errno");
  Check(g_listing.failure != Failure::kBacking || g_listing.read_error != 0 ||
            !g_listing.db.has_directory,
        "answer");
  // A name whose object is gone is no reason: it is looked for again.
  Check(!g_listing.name_was_gone, "answer");
  Check(!g_listing.interrupted_with_entries, "names-lost-to-an-interrupt");
  Check(g_listing.replies == 0 || g_listing.reply_failed, "answer");
  Check(g_listing.counted == 0, "counts-what-was-not-told");
  if (g_listing.read_error == 0) return;
  // The end of a reading that was cut short: every name before it was given.
  for (size_t name = 0; name < kListedNames; ++name) {
    Check(is_error || !g_listing.read[name] || !IsBehind(c, name),
          "names-lost-to-an-error");
  }
}

bool IsAnyGiven() {
  bool any = g_listing.dot || g_listing.dot_dot;
  for (bool given : g_listing.given) any = any || given;
  return any;
}

// What is right of one name, whatever is said of the others.
void CheckName(const Case &c, size_t name) {
  if (!g_listing.given[name]) return;
  NameRow row = c.world.db.rows[name];
  Check(IsBehind(c, name), "a-name-given-again");
  Check(g_listing.there[name] || IsKnown(row), "a-name-made-up");
  // (One whose attributes the cache knows needs no read.)
  Check(!kPlus || row != NameRow::kKnownWell || g_listing.made[name],
        "an-entry-left-out");
}

// The names given are the next ones, with none left out between them.
void CheckNames(const Case &c) {
  bool any = IsAnyGiven();
  bool later = false;
  int names = 0;
  for (size_t name = kListedNames; name-- > 0;) {
    CheckName(c, name);
    if (g_listing.given[name]) {
      later = true;
      ++names;
    } else if (IsBehind(c, name) && g_listing.there[name]) {
      Check(!later, "a-name-missed");
      Check(any, "an-error-as-the-end");
    }
  }
  // The dots come first, if they were read.
  bool no_dots = !later || g_listing.dots_unread;
  Check(no_dots || c.from != 0 || g_listing.dot, "a-name-missed");
  Check(no_dots || c.from >= kFirstName || g_listing.dot_dot, "a-name-missed");
  Check(any || g_listing.read_error == 0, "an-error-as-the-end");
  // Each name is an entry, unless something failed.
  bool failed = g_listing.failed || c.before > Before::kFresh;
  Check(!kPlus || failed || names == g_listing.entries, "an-entry-left-out");
}

void CheckGiven(const Case &c) {
  Check(g_listing.replies == 1 && !g_listing.reply_failed, "answer");
  Check(g_listing.stamped == 1, "access-time");
  Check(!g_listing.out_of_order, "order");
  Check(g_listing.counted == g_listing.entries, "lookups-counted");
  Check(!g_listing.dot || c.from == 0, "a-name-given-again");
  Check(!g_listing.dot_dot || c.from < kFirstName, "a-name-given-again");
  CheckNames(c);
}

// Whether a call failed: else there is no later one to try.
bool Prove(const Case &c) {
  absl::Status answer = Answer(c);
  if (answer.ok()) {
    CheckGiven(c);
  } else {
    CheckTold(c, answer);
  }
  // (Nor is it a failure of the backing's.)
  Check(!g_listing.name_was_gone || !g_listing.read_alone,
        "read-alone-for-nothing");
  // One failure of the backing's is enough: no object is read after it.
  Check(!g_listing.read_after_failure, "reads-on-after-a-failure");
  return g_listing.calls >= c.world.failing_call;
}

#ifdef FAILURE
void ProveEachFailure(Case c) {
  for (After after : std::to_array<After>({AFTERS})) {
    c.world.after = after;
    c.world.failing_call = 1;
    while (Prove(c)) ++c.world.failing_call;
  }
}
#endif

struct World {
  std::array<bool, kListedNames> there = {};
  std::array<NameRow, kListedNames> rows = {};
  bool complete = true;
  bool in_parts = false;
};

// chosen: each row beside a name before it, beside one behind it and alone, a
// name that went without dcfs's knowledge, and listings that are not complete.
constexpr auto kNone = NameRow::kNone;
constexpr auto kKnown = NameRow::kKnown;
constexpr auto kWell = NameRow::kKnownWell;
constexpr auto kListed = NameRow::kListed;
constexpr auto kUnknown = NameRow::kUnknown;
#ifdef ONE_NAME
constexpr std::array kWorlds = {
    World{.there = {false, false}, .rows = {kNone, kNone}},
    World{.there = {true, false}, .rows = {kKnown, kNone}},
    World{.there = {true, false}, .rows = {kWell, kNone}},
    World{.there = {true, false}, .rows = {kListed, kNone}},
    World{.there = {true, false}, .rows = {kUnknown, kNone}},
    World{.there = {false, false}, .rows = {kUnknown, kNone}},
    World{.there = {false, false}, .rows = {kKnown, kNone}},
    World{.there = {false, true}, .rows = {kUnknown, kKnown}},
    World{.there = {true, false}, .rows = {kNone, kNone}, .complete = false},
    World{.there = {false, false}, .rows = {kNone, kNone}, .complete = false},
    World{.there = {true, false}, .rows = {kUnknown, kNone}, .complete = false},
};
#else
constexpr std::array kWorlds = {
    World{.there = {true, true}, .rows = {kKnown, kWell}},
    World{.there = {true, true}, .rows = {kUnknown, kKnown}},
    World{.there = {true, true}, .rows = {kKnown, kUnknown}},
    World{.there = {true, true}, .rows = {kListed, kUnknown}},
    World{.there = {true, true}, .rows = {kUnknown, kListed}},
    World{.there = {true, true}, .rows = {kUnknown, kUnknown}},
    World{.there = {true, true},
          .rows = {kNone, kNone},
          .complete = false,
          .in_parts = true},
    World{.there = {true, true}, .rows = {kKnown, kNone}, .complete = false},
};
#endif

void Prove() {
  for (const World &world : kWorlds) {
    Case c;
    c.world.there = world.there;
    c.world.db.rows = world.rows;
    c.world.db.complete = world.complete;
    c.world.in_parts = world.in_parts;
    c.world.room = kPage;
#ifdef BEFORE
    c.before = Before::BEFORE;
#endif
#ifdef CHANGE
    c.world.CHANGE = true;
#endif
#ifdef WITHOUT
    c.world.WITHOUT = false;
#endif
#ifdef KNOWS_DIRECTORIES
    c.world.db.knows_directories = true;
#endif
#ifdef AT_ROOT
    c.world.directory = kRootInode;
#endif
#ifdef FAILURE
    c.world.failure = Failure::FAILURE;
#endif
    for (off_t from : kFroms) {
      c.from = from;
      if (kRoomForOne) {
        // Beside the dots, if it has those.
        off_t entries = std::max<off_t>(kFirstName - from, 0) + 1;
        c.world.room = kEntry * static_cast<size_t>(entries);
      }
#ifdef FAILURE
      ProveEachFailure(c);
#else
      Prove(c);
#endif
    }
  }
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
#if defined(VACUITY_REFUSE) && defined(NEVER_REFUSED)
  Check(false, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
