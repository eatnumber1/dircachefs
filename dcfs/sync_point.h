// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_SYNC_POINT_H_
#define DCFS_SYNC_POINT_H_

#include <cstdint>
#include <optional>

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
  // The parts of a point, in order. A new directory needs its own fsync only
  // if dcfs does not know the one that holds it.
  enum class Part {
    kStart,
    kChangedDirectories,
    kNewObjects,
    kNewDirectories,
    kOthers,
  };
  enum class Looked { kNothingLeft, kPassedOne, kSynced };

  // Looks at the next row, or goes on to the next part.
  absl::StatusOr<Looked> Look(Context &ctx);
  absl::StatusOr<Looked> LookFor(Context &ctx, DirtyKind kind);
  void GoOnTo(Part part);
  // Which object to sync next for the sake of `object`: itself, or a directory
  // above it whose turn comes first; nullopt if it has to wait.
  absl::StatusOr<std::optional<DirtyObject>> Turn(Context &ctx,
                                                  const DirtyObject &object);
  absl::StatusOr<std::optional<DirtyObject>> TopDirty(
      Context &ctx, const DirtyObject &directory);
  // Whether every name that `id` has in directories whose oldest row is of
  // `dirty_since` (0: none has one) is durable.
  bool NameDurable(const Context &ctx, InodeId id, uint64_t dirty_since) const;
  absl::Status Sync(Context &ctx, const DirtyObject &object);
  absl::Status FsyncAndClear(Context &ctx, const DirtyObject &object);
  // The point goes on past what failed for one object.
  void NoteFailure(InodeId id, absl::Status failed);
  // Clears the rows of the next new objects, if any.
  absl::StatusOr<Looked> ClearNewObjects(Context &ctx);

  DirtyBounds old_;
  Part part_ = Part::kStart;
  // The last object of the part looked at.
  InodeId after_ = 0;
  // As the point began. A directory whose row is younger had none then, or has
  // been synced since: the names it had are durable, whatever has come into it
  // after them. Nothing else is remembered of the directories synced.
  ObjectSnapshot began_ = {};
  // The directories tried. One tried that still has its old row has failed, and
  // is not tried again for each object below it.
  absl::flat_hash_set<InodeId> tried_;
  // OldestDirtyDirectory, once asked. It only gets younger.
  uint64_t directories_dirty_since_ = 0;
  bool asked_directories_ = false;
  int64_t cleared_ = 0;
  absl::Status object_failure_ = absl::OkStatus();
};

}  // namespace dcfs

#endif  // DCFS_SYNC_POINT_H_
