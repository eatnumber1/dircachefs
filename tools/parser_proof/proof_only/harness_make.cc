// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The whole requests MKDIR, MKNOD, SYMLINK and CREATE (dcfs/dir_cache_fs.cc, as
// they are, with CreateChild, RecordNewChild and the entry that is replied),
// for crux-llvm, over the stubs of the database, the backing filesystem and the
// reply (names_stubs.cc, entry_stubs.cc, making_stubs.cc, opening_stubs.cc).

// Proved, from any state that has the cache's invariant (cache_invariant.h) and
// whatever fails:
// - The request leaves the invariant, and has it at each commit and when the
//   syscall is made, also in what a power cut leaves of the database then.
//   (Except of a file created for reading, while it is open and that is not
//   recorded: its attributes may stay known. FileHolds::HoldForReading has what
//   tells the next start.)
// - The syscall is made as the caller (its uid), with the mode and the device
//   number that it asks for.
// - No row that this request inserts for the new object is committed but with
//   its mark in the dirty set; and dcfs notes that the mark is durable only of
//   such a row.
// - An entry is replied only of an object that was made, and the kernel keeps
//   its attributes only if they were read after it was made and nothing changes
//   them unseen, but for a time of access.
// - An object that the syscall says was made and that has no entry is answered
//   EEXIST, on which the kernel forgets that the name is absent, or ENOENT if
//   the name is gone again. One that the syscall denies though it was made, as
//   on a soft NFS mount whose server's answer is lost, is answered to a program
//   so that the kernel looks for the name again (ESTALE).
// - Any other object that is not made is answered with the errno of what ended
//   the request: ENOTSUP in a directory on the boundary, ESTALE in one that has
//   no row, and that of the statement, of the open of the directory or of the
//   syscall that failed. But where the name may be there after the syscall, a
//   program is told ESTALE too, unless the errno is EEXIST or ENOENT.
// - A CREATE that finds the name there and may open what is there (no O_EXCL)
//   tells a program ESTALE, so that it does; for anyone else dcfs opens it, and
//   tells the errno of that. An ELOOP is told as EEXIST. That open is told
//   what the kernel says of the caller's CAP_FSETID.
// - A request that ends before its syscall leaves what is known of the names,
//   unless a directory cannot be opened for the syscall.
// - dcfs asks the kernel to drop its attributes of the directory after any
//   change.
// - Each entry that is sent is counted as a lookup.
// - Where no statement fails and an entry is replied, all that is known is
//   recorded: the name if no other change overlaps the directory; and the
//   attributes of the directory and of the object if none overlaps it and it
//   was read, but for a file that may be written unseen or a time that is no
//   time.
// - Of a CREATE, the file is open and held, for writes if it may be written,
//   when the reply says so, with the handle and the number of its passthrough;
//   and one that is not replied leaves no open.

// With NFS, SOURCE is on a server that forgets a file with its last name and
// that may do what it is told and have its answer lost
// (Context::hidden_files). Then all this holds too, of the links and the names
// that programs may know of, and:
// - Before phase 1, a name that dcfs took in the directory is a file's again,
//   the hidden names that wait there are tried, and none is in the way of the
//   new one.
// - No modification time from before the change is kept after it.
// - An object that is made in a directory of which dcfs does not know all is
//   noted with its row. One that is suspect is not recorded as known, and the
//   kernel keeps none of its attributes.
// - An object that the server has, though the syscall failed, is answered
//   EEXIST if it is not asked for again.

// A run is of one kind of object (MKDIR, SYMLINK, CREATE, or none for a MKNOD),
// which is made, or not (FAILS), though it is there (BUT_CHANGES) or not, or
// whose directory cannot be opened for it (NOT_OPENED) or is on the boundary
// (ON_THE_BOUNDARY). The directory's attributes can be read after an object was
// made there, or not (UNREADABLE); the other runs are of both. Of a new
// symlink, another request recorded the target meanwhile (TARGET_CACHED), or
// not. On NFS, no hidden name waits or is in the way in the runs of a directory
// that cannot be read (QUIET): what is done about one leaves no more than a
// state that such a run may begin with, or a directory with no row, in which
// nothing is made.

// Not covered: a name in mountpoints=; an object with xattrs; a MKNOD of a
// FIFO, a socket or a device; a CREATE that opens a file that was there, or
// that dcfs has open or holds already; a statx of the new object's descriptor
// that says ENOENT; a drop of the kernel's attributes that fails, which dcfs
// only logs; a directory whose row's delete
// was refused (PendingDeletes), which has no link, so that nothing can be made
// in it; that the row has the hold of
// what the kernel may store to, as an open or ReinstateInode gave it (UpsertRow
// in making_stubs.cc, HasARow in names_stubs.cc); and the statements of
// BeginCreate and UpsertInode and the counting of a CREATE's open, for which
// there are stubs. Nor, of an object that the syscall denies though it was
// made: the mark of the row that the second lookup gives it (dcfs/backing.cc,
// RecordChild); a request that dcfs is not shown a program for, as nfsd's; an
// ENOENT, which is taken to be true; and what is answered to the requests that
// follow (DirCacheFS::TakeFailedMake).

// Nor where a source answers another errno of a stale handle than dcfs has
// (AsTheSourceAnswers).

// Nor, on NFS: a symlink whose target another request recorded; more than
// one hidden name that waits in the directory; one of an earlier run that
// waits until its file is looked up (HiddenFiles::IsPrior); a cache that
// missed removals (HiddenNameNotes::Before); a name that dcfs took in
// another directory, which a change of a hidden name gives back too; and
// MayStoreUnseen itself, for which there is a stub. (That a file whose name
// dcfs took and could not give back yet is suspect, and its directory, a
// rename shows.)

#include <fcntl.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstdint>

#include "absl/status/status.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/fuse_request.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/names_ghost.h"
#include "tools/parser_proof/proof_only/names_harness.h"

#ifdef NFS
#include "tools/parser_proof/nfs_names_ghost.h"
#endif

namespace dcfs {
namespace {

#ifdef CREATE
constexpr bool kIsOpened = true;
#else
constexpr bool kIsOpened = false;
#endif
#ifdef MKDIR
constexpr bool kIsDirectory = true;
#else
constexpr bool kIsDirectory = false;
#endif
#ifdef SYMLINK
constexpr bool kIsSymlink = true;
#else
constexpr bool kIsSymlink = false;
#endif
#ifdef TARGET_CACHED
constexpr bool kTargetCached = true;
#else
constexpr bool kTargetCached = false;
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
#ifdef UNREADABLE
constexpr bool kUnreadable = true;
#else
constexpr bool kUnreadable = false;
#endif

// The directory is on the boundary: the request ends at once.
#ifdef ON_THE_BOUNDARY
constexpr bool kOnTheBoundary = true;
#else
constexpr bool kOnTheBoundary = false;
#endif

// The rarest that a run is for: the object recorded and replied; a change
// behind an error.
[[maybe_unused]] bool Rarest(bool success) {
  if (kOnTheBoundary) return g_names.replied;
  if (kNotOpened) return g_names.open_refused;
  if (kFails) {
    return g_names.asked &&
           (g_names.objects[kDestination].links != 0) == kButChanges;
  }
  return success && g_names.db.dentries[0].kind == LookupResult::Kind::kFound &&
         g_names.db.rows[kDestination].known != kIsOpened;
}

#if defined(VACUITY_ACCEPT) || defined(VACUITY_REFUSE)
// For a vacuity run one way to what it looks for is enough, and crux finds it
// sooner if it has fewer to look at. Each line makes choices that Prove leaves
// open, as one of their answers has them, so this is a start that the proof has
// too.
void ChooseOneWay() {
  g_names.checks_the_invariant = false;  // the proof itself checks it
  // "owned", and no to "suspect", "no-times", "known", "late",
  // "directory-forgotten" and, where it is asked, "unreadable".
  g_names.objects[kOldDirectory] = {
      .is_dir = true, .owned = true, .unreadable = kUnreadable};
  g_names.db.rows[kOldDirectory] = {};
  // No to "cached-name" and "name-taken".
  g_names.db.dentries[0] = {};
  g_names.holds[0] = 0;
#ifdef NFS
  g_nfs_names.late[kOldDirectory] = false;  // as it is not suspect
  // No to "a-name-waits", and to a name in the way.
  g_nfs_names.directories[kOldDirectory].quiet = true;
#endif
}
#endif

absl::Status AskIt(DirCacheFS &fs, FuseRequest &request) {
  AssertMayWaitForDisk();
  Request state;
  InodeId parent = kIds[kOldDirectory];
  if (kOnTheBoundary) {
    parent = kBoundary;
    g_names.error = ENOTSUP;
  }
  if (kIsOpened) {
    return fs.Create(state, request, parent,
                     {.name = "a",
                      .flags = g_names.flags,
                      .mode = S_IFREG | g_names.mode,
                      .kill_suidgid = g_names.kill_suidgid});
  }
  if (kIsDirectory) {
    return fs.Mkdir(state, request, parent, "a", g_names.mode);
  }
  if (kIsSymlink) {
    return fs.Symlink(state, request, "t", parent, "a");
  }
  return fs.Mknod(state, request, parent, "a", S_IFREG | g_names.mode,
                  g_names.device);
}

void Prove() {
  g_names.on_nfs = kIsNfs;
#ifdef QUIET
  g_nfs_names.directories[kOldDirectory].quiet = true;
#endif
  g_names.one_name = true;
  g_names.gives_a_name = true;
  g_names.makes_an_object = true;
  g_names.caller = Any32("caller");
  g_names.mode = Any32("mode");
  Assume((g_names.mode & S_IFMT) == 0);
  g_names.device = Any32("device");
  g_names.fails = kFails;
  g_names.changes_though_it_fails = kButChanges;
  g_names.not_opened = kNotOpened;
  g_names.by_a_program = Either("by-a-program");
  g_names.owner_may_change = Either("owner-may-change");
  g_names.failing_probe = static_cast<Probe>(Any32("failing-probe"));
  Assume(g_names.failing_probe <= Probe::kXattrs);
  // (Apart where both in one run take too long.)
#ifdef PROBE_FAILS
  Assume(g_names.failing_probe != Probe::kNone);
#endif
#ifdef NO_PROBE_FAILS
  g_names.failing_probe = Probe::kNone;
#endif
  // (Of the two sides one each is enough, and found sooner. The former is also
  // enough for a canary.)
#if defined(VACUITY_ACCEPT) || defined(ALL_GOES_WELL)
  g_names.failing_probe = Probe::kNone;
#endif
#if defined(VACUITY_ACCEPT) && defined(PROBE_FAILS)
  // (The one that a request survives.)
  g_names.failing_probe = Probe::kXattrs;
#endif
#if defined(VACUITY_REFUSE) && !defined(NO_PROBE_FAILS)
  g_names.failing_probe = Probe::kOpen;
#endif
  if ((kNotOpened || (kFails && !kButChanges)) && Either("name-taken")) {
    g_names.holds[0] = kUnseen;
  }
  g_names.objects[kOldDirectory].is_dir = true;
  g_names.objects[kOldDirectory].unreadable =
      kFails || kNotOpened ? Either("unreadable") : kUnreadable;
  MayBeSuspect(kOldDirectory);
  AnyKnowledge(kOldDirectory);
  MayBeLate(kOldDirectory);
  MayBeForgotten(kOldDirectory);
  // The object is not there yet, nor is its row, of which nothing follows.
  Object &made = g_names.objects[kDestination];
  made.is_dir = kIsDirectory;
  made.is_symlink = kIsSymlink;
  g_names.target_cached = kTargetCached;
  made.links = 0;
  made.forgotten = true;
  made.unseen = !made.is_dir && Either("may-be-stored-to-unseen");
  made.written = made.unseen && Either("may-be-written");
  AnyKnowledge(kDestination);
  made.unrecorded = false;
#if defined(VACUITY_ACCEPT) || defined(ALL_GOES_WELL)
  made.unseen = made.written = made.no_times = false;
  made.owned = true;
#endif
  if (kIsOpened) {
    g_names.opens_what_it_makes = true;
    uint32_t writes = Either("write-only") ? O_WRONLY : O_RDWR;
    g_names.flags = O_CREAT | (Either("exclusive") ? O_EXCL : 0) |
                    (Either("reads") ? O_RDONLY : writes);
    g_names.kill_suidgid = Either("kill-suidgid");
  }
  g_names.db.rows[kDestination] = {.present = false};
  MayKnowTheName(0);
#if defined(VACUITY_ACCEPT) || defined(VACUITY_REFUSE)
  ChooseOneWay();
#endif
  AnyRest();

  absl::Status answer = Serve(
      [](DirCacheFS &fs, FuseRequest &request) { return AskIt(fs, request); });

  [[maybe_unused]] bool success = CheckAfterMaking(answer);
  CheckErrorOfMaking(answer);
  Check(!g_names.known_dirty || NotedNeeds() == NeedsOfTheMade(),
        "noted-needs");
  // The open is there exactly if it was replied.
  bool opened = success && kIsOpened;
  Check(made.open == opened && made.held == opened, "open-left");
#ifdef VACUITY_ACCEPT
  Check(!Rarest(success), "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(answer.ok() || !(kOnTheBoundary ||
                         (kNotOpened ? g_names.open_refused : g_names.asked)),
        "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
