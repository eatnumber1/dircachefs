// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A whole request: RENAME and RENAME2 (dcfs/dir_cache_fs.cc:Rename, as it is,
// with PlanRename and what it calls there), for crux-llvm, over the stubs of
// the database, the backing filesystem and the reply (names_stubs.cc).

// Proved, for any flags and whatever fails:
// - The database never says other than the backing filesystem has, at each
//   commit and when the syscall is made.
// - The caller is told of a rename exactly if the syscall said that there was
//   one.
// - dcfs asks the kernel to drop its attributes of all that changed, behind an
//   error too.
// - A replaced object's row goes only with its last link and not while it is
//   open, unless its handle was found to reach nothing. It is then kept for the
//   kernel, if it could be opened before, but not where the filesystem renames
//   held files.
// - Where no statement fails, all that is known is recorded: each name whose
//   directory no other change overlaps, the attributes of each object that none
//   overlaps and that was read, and that the row of a replaced object that is
//   gone goes. Not the attributes of a file that may be written unseen, nor
//   any with a time that is no time. Of a replaced file that could not be read,
//   the link is counted off, and the row goes if that was the last that it knew
//   of.

// A run is of one kind of rename, and all of them together are all renames: the
// names are in two directories, or in one (ONE_DIRECTORY); the new one holds a
// file, a directory (A_DIRECTORY), nothing (NO_OBJECT) or the object that is
// moved (SAME_OBJECT); it is an exchange (EXCHANGE) or not; the syscall fails
// (FAILS), having done the rename (BUT_CHANGES) or not, a directory cannot be
// opened for it (NOT_OPENED), or neither, and phase 3 cannot read UNREADABLE;
// or the request ends at a lookup before, or for want of a directory's row
// (ENDS_AT_A_LOOKUP).

// Not covered: a name in mountpoints=; a directory that is a stub; an
// object that is one of the two directories (the kernel sends no such
// rename); a new name that is the old one; deletes refused earlier
// (RetryRefusedDeletes), and that one refused now is noted for the retry
// (NoteRefused, for which there is a stub), or that the descriptor of a
// replaced object whose row cannot be read is kept for it (NoteUnread);
// dcfs's list of the files that were written (written_), which is empty here; a
// drop of the kernel's attributes that fails, which dcfs only logs; a commit
// that fails but is durable; a held file that an NFS client only renames
// (names_stubs.cc); and the statements of BeginRename, for which there is a
// stub: that both names and the attributes of all that the plan changes are
// unknown, and dirty, before the syscall is assumed, and only that the plan
// names all that changes is proved.

// RENAME_*: include-cleaner takes the last definition for the one that is used,
// and <stdio.h> repeats them after this.
#include <linux/fs.h>  // NOLINT(misc-include-cleaner): see above

#include <cstddef>
#include <cstdint>

#include "absl/status/status.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/metadata_cache.h"
#include "fusewire/fuse_request.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/names_ghost.h"
#include "tools/parser_proof/proof_only/names_harness.h"

namespace dcfs {
namespace {

#ifdef ONE_DIRECTORY
constexpr size_t kSecondDirectory = kOldDirectory;
#else
constexpr size_t kSecondDirectory = kNewDirectory;
#endif
#ifdef SAME_OBJECT
constexpr bool kSameObject = true;
#else
constexpr bool kSameObject = false;
#endif
#ifdef EXCHANGE
constexpr bool kExchange = true;
#else
constexpr bool kExchange = false;
#endif
#ifdef A_DIRECTORY
constexpr bool kReplacesADirectory = true;
#else
constexpr bool kReplacesADirectory = false;
#endif
#ifdef ENDS_AT_A_LOOKUP
constexpr bool kEndsAtALookup = true;
#else
constexpr bool kEndsAtALookup = false;
#endif
#ifdef FAILS
constexpr bool kFails = true;
#else
constexpr bool kFails = false;
#endif
#ifdef BUT_CHANGES
constexpr bool kButChanges = true;
#else
constexpr bool kButChanges = false;
#endif
#ifdef NOT_OPENED
constexpr bool kNotOpened = true;
#else
constexpr bool kNotOpened = false;
#endif
// The objects that phase 3 cannot read, a bit for each: a run for each set, so
// that crux knows where each read lies in their vector. For the last one a run
// has both, unless it is one of two (REPLACED_HAS_A_RUN).
#ifdef UNREADABLE
constexpr uint32_t kUnreadable = UNREADABLE;
#else
constexpr uint32_t kUnreadable = 0;
#endif
#ifdef NO_OBJECT
constexpr bool kReplaces = false;
#else
constexpr bool kReplaces = true;
#endif

// The runs whose request ends before the syscall: an exchange with nothing,
// too.
[[maybe_unused]] constexpr bool kNoSyscall =
    kEndsAtALookup || (kExchange && !kReplaces);

// Whether that the source cannot be read is for a run of its own.
constexpr bool kSourceHasARun =
    kExchange ? !kSameObject
              : kReplaces && !kSameObject && !kFails && !kNotOpened;

// And that a replaced file in another directory cannot, as crux may take over
// 15 minutes for both.
#ifdef REPLACED_HAS_A_RUN
constexpr bool kReplacedHasARun = true;
#else
constexpr bool kReplacedHasARun = false;
#endif

// What the two names hold.
constexpr InodeId kReplaced = kReplaces ? kIds[kDestination] : 0;
void AnyNames() {
  g_names.directory[1] = kSecondDirectory;
  g_names.holds[0] = kIds[kSource];
  if (kEndsAtALookup && Either("no-source")) g_names.holds[0] = 0;
  g_names.holds[1] = kSameObject ? g_names.holds[0] : kReplaced;
  for (size_t at : {kOldDirectory, kNewDirectory}) {
    g_names.objects[at].is_dir = true;
    if (kEndsAtALookup) MayBeForgotten(at);
  }
}

void AnyObjects() {
  Object &source = g_names.objects[kSource];
  Object &replaced = g_names.objects[kDestination];
  source.is_dir = Either("directory");
  replaced.is_dir = kExchange ? Either("directory") : kReplacesADirectory;
  for (size_t at : {kSource, kDestination}) {
    Object &object = g_names.objects[at];
    object.unseen = !object.is_dir && Either("may-be-written-unseen");
    AnyLinks(at);
  }
  AnyUse(replaced);
  // Whether the source's filesystem is one that renames a held file it removes
  // is for a run each, where crux may take over 15 minutes for both.
#ifdef RENAMES_HELD
  g_names.renames_held = RENAMES_HELD;
#endif
  for (size_t at = 0; at < kObjects; ++at) {
    Object &object = g_names.objects[at];
    object.unreadable = ((kUnreadable >> at) & 1) != 0;
    AnyKnowledge(at);
  }
  // The last that is read into the vector, and one that is read apart.
  if (!kReplacedHasARun) replaced.unreadable = Either("unreadable");
  if (!kSourceHasARun) source.unreadable = Either("unreadable");
}

// The rarest that a run is for: an object replaced for good, where there is
// one; a change behind an error.
[[maybe_unused]] bool Rarest(bool success) {
  const Object &source = g_names.objects[kSource];
  if (kNoSyscall) return g_names.replied;
  if (kFails) return source.changed;
  if (kNotOpened) return g_names.asked && source.dirty;
  if (kSameObject || !kReplaces || kExchange) return success;
  return success && !g_names.db.rows[kDestination].present &&
         !g_names.objects[kDestination].forgotten;
}

void Prove() {
  uint32_t flags = Any32("flags");
  g_names.flags =
      kExchange ? flags | RENAME_EXCHANGE : flags & ~uint32_t{RENAME_EXCHANGE};
  g_names.ends_at_a_lookup = kEndsAtALookup;
  g_names.fails = kFails;
  g_names.changes_though_it_fails = kButChanges;
  g_names.not_opened = kNotOpened;
  AnyNames();
  AnyObjects();
  for (size_t name = 0; name < kNames; ++name) MayKnowTheName(name);

  absl::Status answer = Serve([](DirCacheFS &fs, FuseRequest &request) {
    return fs.Rename(request, kIds[kOldDirectory], "a", kIds[kSecondDirectory],
                     "b", g_names.flags);
  });

  [[maybe_unused]] bool success = CheckAfter(answer, !kExchange);
#ifdef VACUITY_ACCEPT
  Check(!Rarest(success), "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  // A reply that cannot be sent, too.
  Check(answer.ok() || !(g_names.asked || kNoSyscall), "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
