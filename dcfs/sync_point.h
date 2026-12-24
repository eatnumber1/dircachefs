// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_SYNC_POINT_H_
#define DCFS_SYNC_POINT_H_

#include <cstdint>
#include <optional>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"

namespace dcfs {

// One sync point of the backing filesystem, done an object at a time (docs/
// plan/notes/sync-timer-design-2026-12-23.md; formal/writeback.tla): the
// session loop calls Step between two requests, and the point keeps no more of
// an object across steps than its number. An fsync of each directory, which
// covers the new objects it holds; then of each file. fsync(2) makes no name
// durable, so an object is synced only once the directory that holds its name
// has been. A row goes only once its fsync has returned 0.
class SyncPoint {
 public:
  // Of the rows that are `old` enough.
  explicit SyncPoint(const DirtyBounds &old) : old_(old) {}

  // Does the next piece of the point: whether there was one. An object whose
  // open or fsync fails keeps its row, and the point goes on past it
  // (object_failure); a written file's is marked (MarkSyncFailed). Fails if the
  // backing filesystem has stopped (CheckStillRunning) or the cache's database
  // does; the caller then ends the point.
  absl::StatusOr<bool> Step(Context &ctx);

  // How many rows went, and the last object's failure, if any.
  int64_t cleared() const { return cleared_; }
  const absl::Status &object_failure() const { return object_failure_; }

 private:
  // The parts of a point, in order, each a walk of the dirty table: the
  // directories changed since their create; the new objects those cover, and
  // the new directories none does; the rest.
  enum class Part { kStart, kChangedDirectories, kNewObjects, kOthers };
  enum class Looked { kNothingLeft, kPassedOne, kSynced };

  // Whether there is more after this step's share.
  absl::StatusOr<bool> LookOn(Context &ctx);
  // Looks at the next `most` rows, up to one it syncs, or goes on to the next
  // part.
  absl::StatusOr<Looked> Look(Context &ctx, int most);
  absl::StatusOr<Looked> LookAt(Context &ctx, const DirtyRow &row);
  absl::StatusOr<Looked> LookAtDirectory(Context &ctx, const DirtyRow &row);
  absl::StatusOr<Looked> LookAtOther(Context &ctx, const DirtyRow &row);
  Looked GoOn();
  // `row` is done with, and the walk goes past it.
  Looked Pass(const DirtyRow &row);

  // Whether `row` may go with no more than an fsync, and is old enough for
  // this point.
  bool Due(const DirtyRow &row) const;
  // Whether `row` was there when the point began, of a change that may have
  // been of a name.
  bool OldChange(const DirtyRow &row) const;
  // Which directory to sync next for the sake of `directory`: itself, or one
  // above it whose turn comes first; nullopt if it has to wait.
  absl::StatusOr<std::optional<DirtyRow>> TopDirty(Context &ctx,
                                                   const DirtyRow &directory);
  absl::StatusOr<InodeId> Above(Context &ctx, InodeId directory);
  // Whether every name that `id` has in directories whose oldest row is of
  // `dirty_since` (0: none has one) is durable.
  bool NameDurable(const Context &ctx, InodeId id, uint64_t dirty_since) const;
  absl::StatusOr<bool> FileNameDurable(Context &ctx, InodeId id) const;

  // One object's part: whether its row went.
  absl::StatusOr<bool> Sync(Context &ctx, const DirtyRow &object);
  absl::StatusOr<bool> FsyncAndClear(Context &ctx, const DirtyRow &object);
  // The point goes on past what failed for one object.
  void NoteFailure(InodeId id, absl::Status failed);
  // Clears the rows of `covered_`.
  absl::Status ClearNewObjects(Context &ctx);

  DirtyBounds old_;
  Part part_ = Part::kStart;
  // The last row of the walk looked at.
  InodeId after_ = 0;
  // As the point began. A directory whose row is younger had none then, or has
  // been synced since: the names it had are durable, whatever has come into it
  // after them. Nothing else is remembered of the directories synced.
  ObjectSnapshot began_ = {};
  // The directories tried in vain: not tried again for each object below them.
  absl::flat_hash_set<InodeId> failed_;
  // Whether a new object was seen, and a directory whose old change is not
  // durable.
  bool new_objects_ = false;
  bool directory_left_ = false;
  // This step's: the new objects found covered, and whether it had to ask the
  // backing filesystem for a name.
  std::vector<InodeId> covered_;
  bool asked_backing_ = false;
  int64_t cleared_ = 0;
  absl::Status object_failure_ = absl::OkStatus();
};

}  // namespace dcfs

#endif  // DCFS_SYNC_POINT_H_
