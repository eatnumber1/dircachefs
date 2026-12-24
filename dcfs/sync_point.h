// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_SYNC_POINT_H_
#define DCFS_SYNC_POINT_H_

#include <cstdint>
#include <optional>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"

namespace dcfs {

// One sync point of the backing filesystem, done an object at a time (docs/
// plan/notes/sync-timer-design-2026-12-23.md, "One object at a time"; formal/
// writeback.tla): the session loop calls Step between two requests, and the
// point holds nothing of an object across steps, which a request may remove.
//
// The generic way: an fsync of each dirty directory, which covers the new
// objects it holds; then of each file, once no directory that holds it is
// dirty. A row goes only once its fsync has returned 0.
class SyncPoint {
 public:
  // Of the rows that are `old` enough.
  explicit SyncPoint(const DirtyBounds &old) : old_(old) {}

  // Syncs the next object that can be, if one is left, and clears its row:
  // whether there was one. Fails with the errno of an open or an fsync, the
  // rows left as they are; the caller then ends the point, since a failing
  // disk fails each. A written file's failed fsync is no such failure: it
  // speaks of that file's data. Its row is marked (MarkSyncFailed), and the
  // point goes on.
  absl::StatusOr<bool> Step(Context &ctx);

  // How many rows went, and the last written file's failure, if any.
  int64_t cleared() const { return cleared_; }
  const absl::Status &file_failure() const { return file_failure_; }

 private:
  // Whether `object` can be synced now: its fsync would cover its row.
  absl::StatusOr<bool> CanSync(Context &ctx, const DirtyObject &object);
  absl::Status Sync(Context &ctx, const DirtyObject &object);
  absl::Status FsyncAndClear(Context &ctx, const DirtyObject &object);
  // `object`'s fsync has failed: a written file's row is marked, and the point
  // goes on; else the failure is the point's.
  absl::Status NoteFailedFsync(Context &ctx, const DirtyObject &object,
                               absl::Status failed);

  DirtyBounds old_;
  DirtyKind kind_ = DirtyKind::kDirectory;
  // The last object of `kind_` looked at.
  InodeId after_ = 0;
  // Context::dirty.seq when no directory was dirty: a row made since has a
  // later one, so until then none is.
  std::optional<uint64_t> no_directory_dirty_at_;
  int64_t cleared_ = 0;
  absl::Status file_failure_ = absl::OkStatus();
};

}  // namespace dcfs

#endif  // DCFS_SYNC_POINT_H_
