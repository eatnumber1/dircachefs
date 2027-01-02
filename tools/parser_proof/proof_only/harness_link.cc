// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A whole request: LINK (dcfs/dir_cache_fs_names.cc:Link, as it is, with what
// it calls there, RecordNewLink, and the entry that is replied), for crux-llvm,
// over the stubs of the database, the backing filesystem and the reply
// (names_stubs.cc, entry_stubs.cc).

// Proved, from any state that has the cache's invariant (cache_invariant.h) and
// whatever fails:
// - The request leaves the invariant, and has it at each commit and when the
//   syscall is made, also in what a power cut leaves of the database then.
// - An entry is replied only of a link that was made, of the object that has
//   the name, and the kernel keeps its attributes only if they were read after
//   the link and nothing changes them unseen, but for a time of access.
// - A link that the syscall says was made and that has no entry is answered
//   EEXIST, on which the kernel forgets that the name is absent. One that the
//   syscall denies though it was made, as on a soft NFS mount whose server's
//   answer is lost, is answered to a program so that the kernel looks for the
//   name again (ESTALE).
// - Any other link that is not made is answered with the errno of what ended
//   the request: EXDEV of a file or a directory on the boundary, ESTALE of a
//   file or a directory that has no row, and that of the question whether the
//   caller may, of the statement or of the syscall that failed. But where the
//   name may be there after the syscall, a program is told ESTALE too, unless
//   the errno is EEXIST or ENOENT.
// - A request that ends before its syscall leaves what is known of the names,
//   unless a directory cannot be opened for the syscall.
// - dcfs asks the kernel to drop its attributes of both objects after any
//   change, or those of the linked object come in the reply.
// - Each entry that is sent is counted as a lookup, and a file that was linked
//   is no longer one without a name.
// - Where no statement fails, an entry is replied and the file could be read,
//   all that is known is recorded: the name if no other change overlaps the
//   directory; the attributes of each of the two that none overlaps and that
//   was read, but for a file that may be written unseen or a time that is no
//   time; and of a file that may be written unseen its links.

// With NFS, SOURCE is on a server that forgets a file with its last name and
// that may do what it is told and have its answer lost
// (Context::hidden_files). Then all this holds too, of the links and the names
// that programs may know of, and:
// - Before phase 1, a name that dcfs took in the directory is a file's again,
//   the hidden names that wait there are tried, none is in the way of the new
//   one, and a file that is named in a directory of which dcfs does not know
//   all is noted.
// - No modification time from before the link is kept after it.
// - An object that is suspect is not recorded as known, and the kernel keeps
//   none of its attributes.
// - A link that the server has, though the syscall failed, is answered EEXIST
//   if it is not asked for again.

// A run is of a link that is made, or that fails (FAILS), having made the link
// (BUT_CHANGES) or not, or whose file or directory cannot be opened
// (NOT_OPENED), or is on the boundary (ON_THE_BOUNDARY); all of them together
// are all links of a file that has a row.

// Assumed, by reading dcfs: a hold that nothing in memory answers for is of a
// file that the kernel does not know (PendingDeletes), so not of this one.

// Not covered: a name in mountpoints=, or an object that was
// removed (harness_link_removed.cc); a file with no name that is not open; one
// that dcfs reads through a descriptor that it keeps after the last close (its
// list of written files, written_, is empty here); a drop of the kernel's
// attributes that fails, which dcfs only logs; the statements of BeginLink, for
// which there is a stub, and that a row that is made again has its hold
// (names_stubs.cc, HasARow).

// Nor, of a link that the syscall denies though it was made: a request that
// dcfs is not shown a program for, as nfsd's; an ENOENT, which is taken to be
// true; and what is answered to the requests that follow
// (DirCacheFS::TakeFailedMake).

// Nor where a source answers another errno of a stale handle than dcfs has
// (AsTheSourceAnswers).

// Nor, on NFS: more than one hidden name that waits in the directory; one of
// an earlier run that waits until its file is looked up
// (HiddenFiles::IsPrior); a cache that missed removals
// (HiddenNameNotes::Before); a name that dcfs took in another directory,
// which a change of a hidden name gives back too; and MayStoreUnseen itself,
// for which there is a stub. (That a file whose name dcfs took and could not
// give back yet is suspect, and its directory, a rename shows.)

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <limits>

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

namespace dcfs {
namespace {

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

// The file or the directory is on the boundary: the request ends at once.
#ifdef ON_THE_BOUNDARY
constexpr bool kOnTheBoundary = true;
#else
constexpr bool kOnTheBoundary = false;
#endif

// The rarest that a run is for: the link recorded and replied; a change behind
// an error.
[[maybe_unused]] bool Rarest(bool success) {
  if (kOnTheBoundary) return g_names.replied;
  if (kFails || kNotOpened) {
    return g_names.asked &&
           g_names.objects[kDestination].changed == kButChanges;
  }
  return success && g_names.db.dentries[0].kind == LookupResult::Kind::kFound &&
         g_names.db.rows[kDestination].known;
}

absl::Status AskIt(DirCacheFS &fs, FuseRequest &request) {
  AssertMayWaitForDisk();
  Request state;
  InodeId source = kIds[kDestination];
  InodeId newparent = kIds[kOldDirectory];
  if (kOnTheBoundary) {
    g_names.error = EXDEV;
    if (Either("of-it")) {
      source = kBoundary;
    } else {
      newparent = kBoundary;
    }
  }
  return fs.Link(state, request, source, newparent, "a");
}

void Prove() {
  g_names.on_nfs = kIsNfs;
  g_names.one_name = true;
  g_names.gives_a_name = true;
  g_names.fails = kFails;
  g_names.changes_though_it_fails = kButChanges;
  g_names.not_opened = kNotOpened;
#if defined(VACUITY_ACCEPT) || defined(VACUITY_REFUSE)
  // (An answer of each kind is found without them, and sooner.)
  g_names.keeps_failed_commits = false;
#endif
  g_names.by_a_program = Either("by-a-program");
  g_names.owner_may_change = Either("owner-may-change");
  if ((kNotOpened || (kFails && !kButChanges)) && Either("name-taken")) {
    g_names.holds[0] = Either("by-it") ? kIds[kDestination] : kUnseen;
  }
  g_names.objects[kOldDirectory].is_dir = true;
  Object &linked = g_names.objects[kDestination];
  linked.unseen = Either("may-be-stored-to-unseen");
  linked.written = linked.unseen && Either("may-be-written");
  AnyUse(linked);
  MayBeSuspect(kOldDirectory);
  MayBeSuspect(kDestination);
  // One that is open may have no name yet (O_TMPFILE).
  linked.links = Any32("links");
  Assume(linked.links != 0 || linked.open);
  // Then the delete of its row may have been refused. (Not on NFS, which has no
  // such files, nor where the syscall denies a link that it made: NFS alone
  // does.)
  linked.to_be_deleted = !kIsNfs && !kButChanges && Either("to-be-deleted");
  // Fewer than a statx can say: one more is to come, and one of the client's.
  Assume(linked.links < std::numeric_limits<uint32_t>::max() - 1);
  g_names.db.rows[kDestination].links = Any32("cached-links");
  Assume(g_names.db.rows[kDestination].links >= linked.links);
  for (size_t at : {kOldDirectory, kDestination}) {
    g_names.objects[at].unreadable = Either("unreadable");
    AnyKnowledge(at);
    MayBeLate(at);
    MayBeForgotten(at);
    Row &row = g_names.db.rows[at];
    Assume(!row.known || row.links == g_names.objects[at].links);
    row.without_times = !row.known && Either("without-times");
  }
  MayKnowTheName(0);
  AnyRest();
  // (A hold that nothing answers for is of a file that the kernel forgot, or
  // never knew: none is left to link then, as nothing has it open.)
  Assume(Any(!linked.to_be_deleted, linked.written,
             !g_names.db.rows[kDestination].held_written));
  Assume(Any(!linked.to_be_deleted, linked.unseen,
             !g_names.db.rows[kDestination].held));

  absl::Status answer = Serve(
      [](DirCacheFS &fs, FuseRequest &request) { return AskIt(fs, request); });

  [[maybe_unused]] bool success = CheckAfterMaking(answer);
  CheckErrorOfMaking(answer);
#ifdef VACUITY_ACCEPT
  Check(!Rarest(success), "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(answer.ok() || !(g_names.asked || kOnTheBoundary), "vacuity-refuse");
#endif
#ifdef A_FAILED_COMMIT_IS_KEPT
  Check(!g_names.disk_has_a_failed_one, "failed-commit-kept");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
