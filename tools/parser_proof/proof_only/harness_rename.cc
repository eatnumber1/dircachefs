// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A whole request: RENAME and RENAME2 (dcfs/dir_cache_fs_names.cc:Rename, as it
// is, with PlanRename and what it calls there), for crux-llvm, over the stubs
// of the database, the backing filesystem and the reply (names_stubs.cc).

// Proved, from any state that has the cache's invariant (cache_invariant.h),
// for any flags and whatever fails:
// - The request leaves the invariant, and has it at each commit and when the
//   syscall is made, also in what a power cut leaves of the database then.
// - The caller is told of a rename exactly if the syscall said that there was
//   one. Else it is told the errno of what ended the request: EINVAL of flags
//   that rename(2) does not take, ENOENT of a source that is not there and of
//   an exchange with nothing, EXDEV of an object behind the boundary, ESTALE of
//   one that had no row when the request began (but ENOENT if a directory's
//   goes meanwhile: row F3270), and that of the lookup, the statement or the
//   syscall that failed.
// - A request that ends before its syscall leaves what is known of the names,
//   unless a directory cannot be opened for the syscall.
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

// With NFS, SOURCE is on a server that forgets a file with its last name and
// that may do what it is told and have its answer lost
// (Context::hidden_files). Then all this holds too, of the links and the names
// that programs may know of, and:
// - Before phase 1, in both directories, a name that dcfs took is a file's
//   again, the hidden names that wait are tried, and none is in the way of the
//   two names; and an object that is named in a directory of which dcfs does
//   not know all is noted.
// - A file loses the new name to a rename that gives it a hidden name if it has
//   no other (ReplaceAt), unless its row or the directory's could not be read.
//   It is held by that name for the kernel, and the name goes once nobody needs
//   the file.
// - A directory in the way that has hidden names alone is emptied, and the
//   rename asked for once more. One that is replaced leaves no note, and
//   nothing is suspected of it.
// - Where the NFS client may have made a name of its own, both objects are
//   suspect, the directory is listed again, and a reading of it that was
//   interrupted is dropped. An object that is suspect is not recorded as known.
// - So are they where the rename failed and its file could not get back the
//   name that dcfs took from it: once it does, their times move.
// - What dcfs knows of the opens of the file that moved is of its new name; but
//   not if both names were its own, for then neither moved.
// - No modification time from before the rename is kept after it.
// - A rename that the server made is done, though the syscall failed, if the
//   old name is found gone. Else the caller is told EINTR, unless both names
//   are found as they were: any other error says that nothing was done.

// A run is of one kind of rename, and all of them together are all renames: the
// names are in two directories, or in one (ONE_DIRECTORY); the new one holds a
// file, a directory (A_DIRECTORY), nothing (NO_OBJECT) or the object that is
// moved (SAME_OBJECT); it is an exchange (EXCHANGE) or not; the syscall fails
// (FAILS), having done the rename (BUT_CHANGES) or not, a directory cannot be
// opened for it (NOT_OPENED), or neither, and phase 3 cannot read UNREADABLE;
// or the request ends at a lookup before, or for want of a directory's row
// (ENDS_AT_A_LOOKUP), or as a directory is on the boundary (ON_THE_BOUNDARY).
// On NFS, a directory that is emptied for a second rename is for runs of its
// own (ONCE_EMPTIED; after ENOTEMPTY, and dcfs does the same after EEXIST), in
// which the lookups after a rename that was done record nothing
// (LOOKUPS_RECORD_NOTHING): they are the ones of the other runs. And so is,
// where crux takes long, a file that is open, one that the kernel knows, and
// one that it does not (IS_OPEN, IS_COUNTED), and one with a hidden name
// (IS_HIDDEN), which can be opened or not (HOLD_FAILS), and an object that
// phase 3 can read or not (SOURCE_IS_UNREADABLE, REPLACED_IS_UNREADABLE).
// PrepareNames is there by its contract (prepared_names.h), which runs of their
// own prove (PREPARES; and WAIT_FOR_THE_OBJECT, names_harness.h). In the runs
// of a planted mistake no hidden name waits or is in the way, and none is to be
// given back (QUIET).

// Not covered: a name in mountpoints=; an object that is one of the two
// directories (the kernel sends no such rename); a new name that is the old
// one; deletes refused earlier (RetryRefusedDeletes), and that one refused now
// is noted for the retry (NoteRefused, for which there is a stub), or that the
// descriptor of a replaced object whose row cannot be read is kept for it
// (NoteUnread); dcfs's list of the files that were written (written_), which is
// empty here; a drop of the kernel's attributes that fails, which dcfs only
// logs; a held file that an NFS client only
// renames (names_stubs.cc); that a row that is made again has the hold of what
// the kernel may store to, as its open or ReinstateInode gave it (HasARow); and
// the statements of BeginRename, for which there is a stub: that both names and
// the attributes of all that the plan changes are unknown, and dirty, before
// the syscall is assumed, and only that the plan names all that changes is
// proved; a replaced object whose row the resolve gave back from its removed
// record, which NoteRemoved settles (harness_settle.cc).

// On NFS neither: a flag that the server takes (the client refuses each), names
// that an earlier run left (HiddenFiles::IsPrior), and what the stubs do, each
// of which has a proof (hidden_step_*, hidden_change_*, hidden_files_*).

// RENAME_*: include-cleaner takes the last definition for the one that is used,
// and <stdio.h> repeats them after this.
#include <linux/fs.h>  // NOLINT(misc-include-cleaner): see above

#include <cerrno>
#include <cstddef>
#include <cstdint>

#include "absl/status/status.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/fuse_request.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/cache_invariant.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/names_ghost.h"
#include "tools/parser_proof/proof_only/names_harness.h"

#ifdef NFS
#include "tools/parser_proof/nfs_names_ghost.h"
#endif
#ifdef PREPARES
#include "tools/parser_proof/prepared_names.h"
#endif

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
[[maybe_unused]] constexpr bool kReplacesADirectory = true;
#else
[[maybe_unused]] constexpr bool kReplacesADirectory = false;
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
// has both.
#ifdef UNREADABLE
constexpr uint32_t kUnreadable = UNREADABLE;
#else
constexpr uint32_t kUnreadable = 0;
#endif
#ifdef HOLD_REFUSED
constexpr DirectoriesThen kDirectoriesThen = DirectoriesThen::HOLD_REFUSED;
#else
constexpr DirectoriesThen kDirectoriesThen = DirectoriesThen::kAny;
#endif
#ifdef NO_OBJECT
constexpr bool kReplaces = false;
#else
constexpr bool kReplaces = true;
#endif

// The request is out of a directory that is on the boundary, or into one: it
// ends at once.
#ifdef ON_THE_BOUNDARY
constexpr bool kOnTheBoundary = true;
#else
constexpr bool kOnTheBoundary = false;
#endif

// The runs whose request ends before the syscall: an exchange with nothing,
// too.
[[maybe_unused]] constexpr bool kNoSyscall =
    kEndsAtALookup || kOnTheBoundary || (kExchange && !kReplaces);

// Whether that the source cannot be read is for a run of its own.
constexpr bool kSourceHasARun =
    kExchange ? !kSameObject
              : kReplaces && !kSameObject && !kFails && !kNotOpened;

#ifdef NFS
#ifdef ONCE_EMPTIED
constexpr bool kEmptiesFirst = true;
#else
constexpr bool kEmptiesFirst = false;
#endif
// Whether the filesystem is asked for the rename and does it, or finds the
// directory that it replaces not empty. By the kernel's rule, which it checks
// before it asks, a directory replaces only a directory, and a file only a
// file.
constexpr bool kOfOneKind = kReplaces && !kExchange && !kSameObject &&
                            !kNoSyscall && !kNotOpened &&
                            (!kFails || kButChanges || kEmptiesFirst);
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
  // (Of two sets of unreadable objects a run for each answer: the time of
  // crux.)
#ifdef MOVES_A_DIRECTORY
  source.is_dir = MOVES_A_DIRECTORY;
#else
  source.is_dir = kDirectoriesThen == DirectoriesThen::kOnlyTheMovedIsGone ||
                  Either("directory");
#endif
#ifdef REPLACES_A_DIRECTORY
  replaced.is_dir = REPLACES_A_DIRECTORY;
#else
  replaced.is_dir = kExchange ? Either("directory") : kReplacesADirectory;
#endif
#ifdef NFS
  if (kOfOneKind) source.is_dir = replaced.is_dir;
#endif
  for (size_t at : {kSource, kDestination}) {
    Object &object = g_names.objects[at];
    object.unseen = !object.is_dir && Either("may-be-written-unseen");
    AnyLinks(at);
  }
  AnyUse(replaced);
  source.open = !source.is_dir && Either("source-open-in-dcfs");
  source.unseen = source.unseen || source.open;
  for (size_t at : {kSource, kDestination}) {
    Object &object = g_names.objects[at];
    object.written = object.unseen && Either("may-be-written");
  }
  // Whether dcfs holds the replaced object, for which it asks if the kernel has
  // it and the filesystem renames no held file, and if it may not, whether a
  // directory is found gone then: a run for each answer, as crux takes over 15
  // minutes for all.
#if defined(HELD) || defined(HOLD_REFUSED)
  replaced.counted = true;
  g_names.renames_held = false;
#endif
#ifdef HELD
  replaced.hold_fails = false;
#endif
#ifdef HOLD_REFUSED
  replaced.hold_fails = true;
  replaced.directories_then = kDirectoriesThen;
#endif
#ifdef NOT_HELD
  Assume(!replaced.counted || g_names.renames_held);
#endif
#ifdef NFS
  // (A hidden name of this file is what may hold it: HoldByHiddenName.)
  g_names.renames_held = true;
  g_nfs_names.hidden = kReplaces && !replaced.is_dir && Either("hidden-before");
#ifdef IS_OPEN
  replaced.open = IS_OPEN;
  replaced.unseen = replaced.unseen || replaced.open;
  replaced.counted = IS_COUNTED;
#endif
#ifdef IS_HIDDEN
  g_nfs_names.hidden = IS_HIDDEN;
  g_nfs_names.hides_as_chosen = true;
#endif
#ifdef HOLD_FAILS
  replaced.hold_fails = HOLD_FAILS;
#endif
#ifdef LOOKUPS_RECORD_NOTHING
  g_names.lookups_record = false;
#endif
#ifdef QUIET
  for (NfsDirectory &directory : g_nfs_names.directories) {
    directory.quiet = directory.none_taken = true;
  }
#endif
#ifdef ONCE_EMPTIED
  g_nfs_names.once_emptied = OnceEmptied::ONCE_EMPTIED;
  g_names.first_errno = ENOTEMPTY;
#endif
  g_names.links_after = Any32("links-after");
  Assume(replaced.links == g_names.links_after + 1);
#endif
  for (size_t at = 0; at < kObjects; ++at) {
    Object &object = g_names.objects[at];
    object.unreadable = ((kUnreadable >> at) & 1) != 0;
    MayBeSuspect(at);
    AnyKnowledge(at);
    MayBeLate(at);
  }
  // The last that is read into the vector, and one that is read apart.
  replaced.unreadable = Either("unreadable");
  if (!kSourceHasARun) source.unreadable = Either("unreadable");
#ifdef SOURCE_IS_UNREADABLE
  source.unreadable = SOURCE_IS_UNREADABLE;
#endif
#ifdef REPLACED_IS_UNREADABLE
  replaced.unreadable = REPLACED_IS_UNREADABLE;
#endif
}

// The rarest that a run is for: an object replaced for good, where there is
// one; a change behind an error.
[[maybe_unused]] bool Rarest(bool success) {
  const Object &source = g_names.objects[kSource];
  if (kNoSyscall) return g_names.replied;
  // (Without a parent, that the request ends there.)
  if (kDirectoriesThen == DirectoriesThen::kAParentIsGone) {
    return g_names.open_refused;
  }
  // (Without the row of the moved object, nothing is recorded.)
  if (kDirectoriesThen == DirectoriesThen::kOnlyTheMovedIsGone) return success;
  if (kFails) return source.changed;
  if (kNotOpened) return g_names.asked && source.dirty;
  if (kSameObject || !kReplaces || kExchange) return success;
  return success && !g_names.db.rows[kDestination].present &&
         !g_names.objects[kDestination].forgotten;
}

#ifdef NFS
// What is so of the names besides, on NFS.
[[maybe_unused]] void CheckTheNamesOnNfs(bool success) {
  for (size_t name = 0; name < kNames; ++name) {
    if (g_names.asked) CheckNameWasPrepared(name);
    if (success) CheckTimeIsTheServers(name);
  }
  Check(!g_names.asked || g_nfs_names.late_noted[kSource],
        "late-name-not-noted");
  Check(!g_names.asked || !kExchange || kSameObject ||
            g_nfs_names.late_noted[kDestination],
        "late-name-not-noted");
  Check(!success || kSameObject || g_nfs_names.opens_follow,
        "opens-by-the-old-name");
  if (!g_nfs_names.client_made) return;
  Check(g_nfs_names.suspected && g_nfs_names.listed_again &&
            g_nfs_names.reading_dropped,
        "clients-name-not-looked-for");
}
// ... and of the object that lost the new name.
[[maybe_unused]] void CheckTheReplacedOnNfs(bool success) {
  if (!kReplaces || kSameObject || !g_names.asked || g_names.flags != 0) return;
  const Object &replaced = g_names.objects[kDestination];
  bool row_gone = !g_names.db.rows[kDestination].present;
  bool unread = g_names.row_unread;
  Check(g_nfs_names.client_asked || unread, "client-not-asked");
  if (!replaced.is_dir) Check(g_nfs_names.hides || unread, "file-lost");
  for (size_t at : {g_names.directory[1], size_t{kDestination}}) {
    const Object &object = g_names.objects[at];
    const Row &row = g_names.db.rows[at];
    Check(Any(!g_nfs_names.left_taken, object.suspect), "times-will-move");
    Check(Any(!g_nfs_names.left_taken, !row.present, !row.known),
          "times-will-move");
  }
  if (!success) return;
  if (replaced.is_dir) {
    Check(g_nfs_names.suspicion_ended || unread, "still-suspect");
    Check(g_nfs_names.fills_refused || unread, "old-links-filled");
    Check(g_nfs_names.note_forgotten || g_nfs_names.note_unread || unread,
          "note-left");
  }
  if (!row_gone || replaced.kept || replaced.forgotten) return;
  Check(!g_nfs_names.hidden, "hidden-for-ever");
  Check(!g_nfs_names.was_hidden || !replaced.counted || replaced.hold_refused,
        "not-kept-for-the-kernel");
}
#endif

// (The kernel's rule: an exchange has no other flag.)
[[maybe_unused]] bool TakesTheFlags() {
  constexpr uint32_t kFlags =
      RENAME_NOREPLACE | RENAME_EXCHANGE | RENAME_WHITEOUT;
  uint32_t flags = g_names.flags;
  return All((flags & ~kFlags) == 0,
             Any((flags & RENAME_EXCHANGE) == 0, flags == RENAME_EXCHANGE));
}

// What the harness begins with.
void AnyStart() {
  uint32_t flags = Any32("flags");
  g_names.flags =
      kExchange ? flags | RENAME_EXCHANGE : flags & ~uint32_t{RENAME_EXCHANGE};
  g_names.on_nfs = kIsNfs;
  g_names.ends_at_a_lookup = kEndsAtALookup;
  g_names.fails = kFails;
  g_names.changes_though_it_fails = kButChanges;
  g_names.not_opened = kNotOpened;
  g_names.one_object = kSameObject || !kReplaces;
#if defined(VACUITY_ACCEPT) || defined(VACUITY_REFUSE)
  g_names.checks_the_invariant = false;
#endif
#ifdef PLANTED
  // (A mistake is found without them, and sooner: crux takes many times as long
  // where a check fails.)
  g_names.keeps_failed_commits = false;
#endif
  AnyNames();
  AnyObjects();
  for (size_t name = 0; name < kNames; ++name) MayKnowTheName(name);
  AnyRest();
}

#ifdef PREPARES
// The contract of PrepareNames (prepared_names.h), from any state from which a
// rename is proved.
void Prove() {
  Request state;
  AnyStart();
  NamesState before;
  absl::Status answer = Serve([&](DirCacheFS &fs, FuseRequest &) {
    AssertMayWaitForDisk();
    before = {.names = g_names, .nfs = g_nfs_names};
    return PrepareNames(&fs, state,
                        {{.directory = kIds[kOldDirectory], .name = "a"},
                         {.directory = kIds[kSecondDirectory], .name = "b"}});
  });
  CheckIsPrepared(before, answer);
#ifdef VACUITY_ACCEPT
  Check(!(answer.ok() && g_names.disk_has_a_failed_one), "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(answer.ok() || !g_names.disk_has_a_failed_one, "vacuity-refuse");
#endif
}
#else
// The whole request.
void Prove() {
  Request state;
  AnyStart();

  absl::Status answer = Serve([&state](DirCacheFS &fs, FuseRequest &request) {
    AssertMayWaitForDisk();
    InodeId parent = kIds[kOldDirectory];
    InodeId newparent = kIds[kSecondDirectory];
    if (kOnTheBoundary) {
      g_names.error = EXDEV;
      if (Either("out-of-it")) {
        parent = kBoundary;
      } else {
        newparent = kBoundary;
      }
    }
    return fs.Rename(state, request, parent, "a", newparent, "b",
                     g_names.flags);
  });

  [[maybe_unused]] bool success = CheckAfter(answer, !kExchange);
  if (!g_names.done) {
    int right = TakesTheFlags() ? g_names.error : EINVAL;
    Check(ToldErrno(answer) == right, "another-errno");
  }
#ifdef NFS
  CheckTheNamesOnNfs(success);
  CheckTheReplacedOnNfs(success);
#endif
#ifdef VACUITY_ACCEPT
  Check(!Rarest(success), "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  // A reply that cannot be sent, too.
  Check(answer.ok() || !(g_names.asked || kNoSyscall), "vacuity-refuse");
#endif
}
#endif

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
