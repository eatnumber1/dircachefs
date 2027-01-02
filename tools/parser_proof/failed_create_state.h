// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the undo of a create's open (DirCacheFS::GiveBackFailedOpen) finds where
// nobody else has the file open: all that harness_give_back.cc assumes, and
// what the stub that a create is proved over (give_back_stub.cc) checks.
#ifndef TOOLS_PARSER_PROOF_FAILED_CREATE_STATE_H_
#define TOOLS_PARSER_PROOF_FAILED_CREATE_STATE_H_

#include "absl/base/thread_annotations.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/disk_wait.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "tools/parser_proof/cache_invariant.h"
#include "tools/parser_proof/open_file_state.h"
#include "tools/parser_proof/open_ghost.h"

namespace dcfs {

// The member itself, which is private. (`row`: a DirCacheFS::HoldRow.)
void GiveBackFailedOpen(DirCacheFS &fs, Request &, const AnswerMark &, InodeId id, bool writable, int row) __asm__(
    "_ZN4dcfs10DirCacheFS18GiveBackFailedOpenERNS_7RequestERKNS_10AnswerMarkEl"
    "bNS0_7HoldRowE") ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

struct MaybeWrittenTag {};
constexpr auto MemberOf(MaybeWrittenTag);
template struct Expose<MaybeWrittenTag, DirCacheFS::HoldRow::kMaybeWritten>;
// The undo, as a create calls it.
inline void GiveBackACreates(DirCacheFS &fs, Request &request,
                             const AnswerMark &mark, bool writable)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  GiveBackFailedOpen(fs, request, mark, kId, writable,
                     static_cast<int>(MemberOf(MaybeWrittenTag())));
}

inline void EachClauseOfAFailedCreate(DirCacheFS &fs, bool writable,
                                      bool reads_move_nothing,
                                      ClauseSink says) {
  SharedFd now = SharedFdOf(fs, kId);
  bool has_write_fd = now.write_fd != SharedFd::WriteFd::kNone;
  bool written = IsAWrittenFile(fs);
  says(All(now.held, now.refs == 1), "undone-beside-others");
  says(now.writable_refs == (writable ? 1 : 0), "undone-as-another");
  says(OpenForWrite(fs).contains(kId) == writable, "undone-as-another");
  says(Any(writable, !has_write_fd), "reader-with-a-write-descriptor");
  says(g_open.kernel.open == (has_write_fd ? 2 : 1),
       "undone-with-another-open");
  says(OpenFilesHeld(fs).contains(kId), "undone-with-no-hold");
  says(Opens(fs).empty(), "undone-with-a-handle");
  says(!BackingFiles(fs).find(kId)->second->was_closed,
       "undone-after-another-open");
  says(
      All(!RemovedObjects(fs).Contains(kId), !RefusedDeletes(fs).contains(kId)),
      "undone-of-a-removed-object");
  says(All(g_open.exists, g_open.transactions == 0), "undone-with-no-row");
  // A phase 1 that failed wrote nothing, and nobody stores to the file by an
  // open that is not replied: the invariant is that of a file that is not open
  // for writing.
  bool writing = All(writable, !g_open.phase_1_failed);
  says(Any(!writing, written), "undone-with-no-written-file");
  says(Any(!writing, g_open.mutation_row), "written-to-and-not-dirty");
  MayBeStoredTo(fs, writing);
  ObjectState file = ObjectIn(fs, g_open, reads_move_nothing, writing);
  // (That the hold of an open to read has no row may be what failed.)
  file.unrecorded = All(!writing, !written);
  EachClause(file, says);
  EachClauseOnDisk(StateOf(g_open.on_disk), says);
  TheClauseOfOthers(says);
}

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_FAILED_CREATE_STATE_H_
