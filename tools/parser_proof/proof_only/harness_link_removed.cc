// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The link of a removed object, which has no row (dcfs/dir_cache_fs_names.cc:
// LinkRemoved, as it is, with MutationReturned, DropKernelAttrs,
// ReplyTimeoutFor and LinkNotCompleted there, and WithStatx and StatOf of
// metadata_cache.cc), for crux-llvm, over the stubs of the record, the
// mutations, the syscall and the reply (link_removed_stubs.cc).

// Proved, whatever fails, for a record whose row has times or none:
// - the syscall is made once, while the change of the directory is in flight,
//   which it is given, and while the guards of the object are held;
// - what it did is recorded while the directory's change is in flight, and only
//   after the guards of the object have ended, so that its fill is not refused;
// - neither is in flight at the reply, or after any failure;
// - the record goes exactly if the object has its row back, after that is
//   noted; else, if the link was made, the record says that it has a name;
// - of a link that was made an entry is replied, of the object as it is now or
//   by the row that it had, and the kernel keeps none of its attributes; but if
//   it was not recorded and the row has no times, the answer is EEXIST;

// - the kernel's attributes of the directory are dropped once the syscall was
//   made, and those of the object if no entry tells it them;
// - any other failure is answered with its errno, a link's through
//   AnswerToFailedMake.

// Not covered: what each function with a stub does, so also a link that the
// syscall denies though it was made (MadeAllTheSame, which harness_link.cc
// has); which mark the record changes under (AnswerMark); what is logged; and
// that Link calls this of a removed object alone.

#include <sys/stat.h>

#include <cerrno>
#include <string_view>

#include "absl/status/status.h"
#include "absl/time/time.h"
#include "bedrock/status.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/fuse_request.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/link_removed_ghost.h"
#include "tools/parser_proof/xattr_read_request.h"
#include "tools/parser_proof/xattr_request_ghost.h"

namespace dcfs {

// The member itself, which is private.
absl::Status
LinkRemoved(DirCacheFS &fs, Request &, FuseRequest &, InodeId src, InodeId newparent, std::string_view newname) __asm__(
    "_ZN4dcfs10DirCacheFS11LinkRemovedERNS_7RequestERNS_11FuseRequestEllNSt3"
    "__117basic_string_viewIcNS5_11char_traitsIcEEEE");

namespace {

void ARecord(bool has_times) {
  new (Cleared(g_link_removed)) LinkRemovedGhost();
  g_link_removed.error = StatusToErrno(AnyErrno());
  CachedAttr &row = g_link_removed.record.row;
  row.fuse_gen = Any32("generation");
  row.st.st_mode = S_IFREG;
  row.st.st_size = kRowSize;
  if (has_times) {
    row.times = StatxTimeSet{.atime = absl::UnixEpoch(),
                             .mtime = absl::UnixEpoch(),
                             .ctime = absl::UnixEpoch()};
  }
}

// After a link that was made.
void CheckMade(const absl::Status &answer, bool has_times) {
  const LinkRemovedGhost &ghost = g_link_removed;
  Check(ghost.erased == ghost.recorded, "record-not-let-go");
  Check(ghost.record.named == !ghost.recorded, "name-not-noted");
  Check(ghost.directory_dropped, "directory-not-dropped");
  Check(!ghost.answered_as_failed, "failed-though-made");
  Check(ghost.entry_replied == (ghost.recorded || has_times), "no-entry");
  if (ghost.entry_replied) return;
  Check(StatusToErrno(answer) == EEXIST, "another-errno");
  Check(ghost.object_dropped, "object-not-dropped");
}

// After any other failure.
void CheckNotMade(const absl::Status &answer) {
  const LinkRemovedGhost &ghost = g_link_removed;
  Check(!answer.ok() && StatusToErrno(answer) == ghost.error, "another-errno");
  Check(!ghost.entry_replied && !ghost.erased && !ghost.record.named,
        "changed-though-not-made");
  Check(ghost.answered_as_failed == ghost.asked, "not-asked-again");
  Check(ghost.directory_dropped == ghost.asked, "directory-not-dropped");
  Check(ghost.object_dropped == ghost.asked, "object-not-dropped");
}

void ProveOf(bool has_times) {
  ARecord(has_times);
  Request state;
  LinkRemovedKernel kernel;
  AskedRequest asked(kLinkParent, kRequestCaller);
  asked.ctx().kernel_cache = &kernel;
  absl::Status answer = LinkRemoved(asked.fs(), state, asked.request(),
                                    kRequestInode, kLinkParent, kLinkName);
  const LinkRemovedGhost &ghost = g_link_removed;
  Check(!ghost.directory_held && !ghost.guards_held, "still-in-flight");
  if (ghost.linked) {
    CheckMade(answer, has_times);
  } else {
    CheckNotMade(answer);
  }
#ifdef VACUITY_ACCEPT
  Check(!(answer.ok() && ghost.recorded), "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(answer.ok() || !ghost.linked || ghost.entry_replied, "vacuity-refuse");
#endif
}

void Prove() {
  AssertMayWaitForDisk();
  ProveOf(/*has_times=*/true);
  ProveOf(/*has_times=*/false);
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
