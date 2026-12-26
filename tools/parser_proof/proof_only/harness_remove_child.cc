// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A whole request: UNLINK and RMDIR (dcfs/dir_cache_fs.cc:RemoveChild, as it
// is, with what it calls there and RecordPhase3Attrs), for crux-llvm, over the
// stubs of the database, the backing filesystem and the reply
// (names_stubs.cc).

// Proved, whatever fails: the database never says other than the backing
// filesystem has, at each commit and when the syscall is made; the caller is
// told of a removal exactly if there was one; the kernel's attributes of both
// objects are dropped after any change; the row of an open file stays; a
// removed object that the kernel holds is kept for it. Where no statement
// fails, all that is known is recorded: the absent name if no other change
// overlaps the directory, the attributes of each object that none overlaps and
// that was read, and that the row of an object that is gone goes. Of a file
// that could not be read, the link is counted off, and the row goes if that was
// the last that it knew of.

// A run is of a file or of a directory (RMDIR), and all of them together are
// all removals: the syscall fails (FAILS), having removed the name
// (BUT_CHANGES) or not, the directory cannot be opened for it (NOT_OPENED), or
// neither; or the request ends at the lookup before, or for want of the
// directory's row (ENDS_AT_A_LOOKUP).

// Not covered: a parent that is a stub, an object that is of the other kind
// than the request (the kernel sends no such removal), deletes refused earlier
// (RetryRefusedDeletes), a commit that fails but is durable, a held file that
// an NFS client only renames, and the statements of BeginRemove, for which
// there is a stub (names_stubs.cc).
#include <cstddef>

#include "absl/status/status.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/metadata_cache.h"
#include "fusewire/fuse_request.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/names_ghost.h"
#include "tools/parser_proof/proof_only/names_harness.h"

namespace dcfs {
namespace {

#ifdef RMDIR
constexpr bool kIsDir = true;
#else
constexpr bool kIsDir = false;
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

// The rarest that a run is for: an object that is gone for good; a change
// behind an error.
[[maybe_unused]] bool Rarest(bool success) {
  const Object &removed = g_names.objects[kDestination];
  if (kEndsAtALookup) return g_names.replied;
  if (kFails || kNotOpened) {
    return g_names.asked && removed.changed == kButChanges;
  }
  return success && !g_names.db.rows[kDestination].present &&
         !removed.forgotten;
}

void Prove() {
  g_names.one_name = true;
  g_names.ends_at_a_lookup = kEndsAtALookup;
  g_names.fails = kFails;
  g_names.changes_though_it_fails = kButChanges;
  g_names.not_opened = kNotOpened;
  g_names.holds[0] = kIds[kDestination];
  Object &removed = g_names.objects[kDestination];
  if (kEndsAtALookup) {
    if (Either("no-object")) g_names.holds[0] = 0;
    MayBeForgotten(kOldDirectory);
  }
  g_names.objects[kOldDirectory].is_dir = true;
  removed.is_dir = kIsDir;
  removed.unseen = !kIsDir && Either("may-be-written-unseen");
  AnyLinks(kDestination);
  AnyUse(removed);
  for (size_t at : {kOldDirectory, kDestination}) {
    g_names.objects[at].unreadable = Either("unreadable");
    AnyKnowledge(at);
  }
  MayKnowTheName(0);

  absl::Status answer = Serve([](DirCacheFS &fs, FuseRequest &request) {
    InodeId parent = kIds[kOldDirectory];
    return kIsDir ? fs.Rmdir(request, parent, "a")
                  : fs.Unlink(request, parent, "a");
  });

  [[maybe_unused]] bool success = CheckAfter(answer, /*takes_a_name=*/true);
#ifdef VACUITY_ACCEPT
  Check(!Rarest(success), "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(answer.ok() || !(g_names.asked || kEndsAtALookup), "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
