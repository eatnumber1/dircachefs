// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_FILE_HOLDS_H_
#define DCFS_FILE_HOLDS_H_

#include <cstdint>
#include <vector>

#include "absl/base/thread_annotations.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/disk_wait.h"
#include "dcfs/metadata_cache.h"
#include "ringwork/co.h"
#include "ringwork/mutex.h"

namespace dcfs {

// Which files this run holds for their opens, and which are open for writing;
// and the held_inodes row that tells the next start of each. (A file that was
// written and may be mapped still is WrittenFiles'.) Context's open_for_write,
// open_files and unmarked_holds point into it for as long as it lives. What
// changes one of them takes a mark of its file (AnswerMark). Not thread-safe.
class FileHolds {
 public:
  // `ctx` must outlive it.
  explicit FileHolds(Context &ctx);
  ~FileHolds();
  // Neither copied nor moved: `ctx` points into it.
  FileHolds(FileHolds &&) = delete;
  FileHolds &operator=(FileHolds &&) = delete;
  FileHolds(const FileHolds &) = delete;
  FileHolds &operator=(const FileHolds &) = delete;

  // The first writable open of `id` begins, or its last one ends.
  void BeginWriting(const AnswerMark &mark, InodeId id);
  void EndWriting(const AnswerMark &mark, InodeId id);
  bool IsWriting(InodeId id) const { return writing_.contains(id); }
  const absl::flat_hash_set<int64_t> &Writing() const { return writing_; }

  // Holds `id` for its opens, or no longer: in memory alone (Reconcile sees to
  // the row). Whether it was not held yet.
  bool Hold(const AnswerMark &mark, InodeId id);
  void LetGo(const AnswerMark &mark, InodeId id);
  bool Holds(InodeId id) const { return held_.contains(id); }

  // Makes `id`'s held_inodes row what its holds want (the rule is at
  // ReconcileRow's definition): writes it, with no copy, or deletes it, or
  // nothing. Idempotent; called where the holds of `id` change. A hold for
  // reading whose row could not be written is unmarked until it is.
  absl::Status Reconcile(const AnswerMark &mark, InodeId id);
  // The hold of an open for reading, before its reply: a new one's row
  // (HoldInode), or one it joins (Reconcile). If that cannot be written the
  // open goes on all the same, unmarked, once nothing on the disk says that
  // every open has its row: the cache's mark is gone, durably
  // (CacheMark::Remove; formal/full_cache.tla), or at once if no read moves an
  // access time (ReadsMoveNoAtime). Fails, with what kept the row from being
  // written, only if the mark cannot be removed.
  absl::Status HoldForReading(const AnswerMark &mark, InodeId id, bool joins)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // The two that change the cache's mark, which there has to be. Neither is
  // begun in a transaction: it may wait for the other, which may wait for the
  // write lock. An error of OpenUnmarked means that the request was cancelled.
  //
  // For HoldForReading, whose caller has marked `id`: takes the mark away and
  // has `id` unmarked. False if the mark cannot be removed.
  co::Co<absl::StatusOr<bool>> OpenUnmarked(InodeId id)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // Makes the mark, once every row is durable. False, and no mark, if a hold is
  // unmarked.
  co::Co<absl::StatusOr<bool>> MakeMark()
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // `id`'s row, which it wants, could not be written.
  void NoteUnmarked(const AnswerMark &mark, InodeId id);
  // A record of `id`'s attributes ended its hold's row with it: if it is held
  // no more, it is not unmarked either.
  void MarkRecorded(const AnswerMark &mark, InodeId id);
  bool AnyUnmarked() const { return !unmarked_.empty(); }
  // Reconciles each unmarked hold, up to a bound. Stops at the first whose row
  // still cannot be written, and returns why. Marks each itself.
  absl::Status WriteUnmarked();

 private:
  // Reconcile's rule, applied.
  absl::Status ReconcileRow(InodeId id);
  // `id` has just left unmarked_: if a mutation's row was kept for it, a sync
  // point may clear that now, and is due for it. One that was only read has
  // none, and wakes no disk. Returns whether it had one.
  bool NoteNoLongerKept(InodeId id);

  Context &ctx_;
  // The order of the cache's mark (formal/full_cache_two.tla): its maker keeps
  // it from the look for unmarked holds until the mark is durable, and an open
  // that takes the mark away until its file is in unmarked_.
  co::Mutex mark_order_;
  // The inodes whose BackingFile has writable_refs > 0 (see
  // Context::open_for_write).
  absl::flat_hash_set<int64_t> writing_;
  // The files that are open, and those whose last record failed (see
  // Context::open_files).
  absl::flat_hash_set<int64_t> held_;
  // The holds whose held_inodes row Reconcile wanted and could not write (see
  // Context::unmarked_holds). A writer's whose row DESTROY could not write too
  // (NoteUnmarked), which keeps the stop from being clean.
  absl::flat_hash_set<int64_t> unmarked_;
  // Those of them that WriteUnmarked has still to look at, the next one last,
  // so that a request's end does not sort them all.
  std::vector<InodeId> to_reconcile_;
};

}  // namespace dcfs

#endif  // DCFS_FILE_HOLDS_H_
