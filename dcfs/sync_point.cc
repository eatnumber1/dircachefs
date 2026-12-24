// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/sync_point.h"

#include <asm-generic/errno.h>
#include <fcntl.h>
#include <sys/stat.h>

#include <cstdint>
#include <optional>
#include <utility>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/types/source_location.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/fd.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/status.h"

namespace dcfs {
namespace {

// Whether the kernel may be writing to `id` now, or still may for a mount that
// is gone, or its hold has no row: no sync point clears its row, whatever its
// steps (formal/dcfs_sync.tla, SyncKeepsWriting).
bool Kept(const Context &ctx, InodeId id) {
  return (ctx.open_for_write != nullptr && ctx.open_for_write->contains(id)) ||
         (ctx.unmarked_holds != nullptr && ctx.unmarked_holds->contains(id)) ||
         ctx.dead_held.contains(id);
}

}  // namespace

absl::StatusOr<bool> SyncPoint::Step(Context &ctx) {
  while (true) {
    ASSIGN_OR_RETURN(std::optional<DirtyObject> next,
                     NextDirty(ctx, kind_, after_, old_));
    if (!next.has_value()) {
      if (kind_ == DirtyKind::kOther) return false;
      kind_ = DirtyKind::kOther;
      after_ = 0;
      continue;
    }
    after_ = next->id;
    ASSIGN_OR_RETURN(bool can, CanSync(ctx, *next));
    if (!can) continue;
    RETURN_IF_ERROR(Sync(ctx, *next));
    return true;
  }
}

absl::StatusOr<bool> SyncPoint::CanSync(Context &ctx,
                                        const DirtyObject &object) {
  if (Kept(ctx, object.id)) return false;
  // A row that outlived its inode, and any directory.
  if (object.mode == 0 || S_ISDIR(object.mode)) return true;
  if (!S_ISREG(object.mode)) return false;
  // The names' directories, first (formal/writeback.tla, NameDurable). One
  // that dcfs knows no name of may be anywhere, a new object too: any
  // directory's fsync may be the one that brings it (KnownToHold).
  ASSIGN_OR_RETURN(Holders holders, HoldersOf(ctx, object.id));
  if (holders.known) return !holders.dirty;
  if (no_directory_dirty_at_ == ctx.dirty.seq) return true;
  ASSIGN_OR_RETURN(bool dirty, AnyDirectoryDirty(ctx));
  if (!dirty) no_directory_dirty_at_ = ctx.dirty.seq;
  return !dirty;
}

absl::Status SyncPoint::Sync(Context &ctx, const DirtyObject &object) {
  // A row that outlived its inode stands for nothing: the cache holds nothing
  // about it, and its names were its directories' rows'.
  if (object.mode == 0) {
    ASSIGN_OR_RETURN(int64_t cleared,
                     ClearSynced(ctx, BeginObjectSync(ctx), object.id));
    cleared_ += cleared;
    return absl::OkStatus();
  }
  Scope scope(*ctx.events, ctx, &ProtocolEvents::SyncBegin,
              &ProtocolEvents::SyncEnd);
  return scope.Finish(FsyncAndClear(ctx, object));
}

absl::Status SyncPoint::FsyncAndClear(Context &ctx, const DirtyObject &object) {
  absl::StatusOr<FileDescriptor> fd =
      OpenNode(ctx, object.id,
               O_RDONLY | O_NONBLOCK | O_NOFOLLOW |
                   (S_ISDIR(object.mode) ? O_DIRECTORY : 0));
  if (!fd.ok()) {
    // The object is gone, and OpenNode has forgotten its row in `inodes`: the
    // next point finds the dirty row alone.
    if (StatusToErrno(fd.status()) == ESTALE) return absl::OkStatus();
    return fd.status();
  }
  ObjectSnapshot before = BeginObjectSync(ctx);
  // Model: the sync request's first step (S1From).
  ctx.events->ObjectSyncing(ctx, object.id);
  ctx.NoteBackingCall("fsync");
  ctx.events->BackingCall(ctx, "fsync", absl::SourceLocation::current());
  if (absl::Status synced = FsyncFd(*fd, /*datasync=*/false); !synced.ok()) {
    return NoteFailedFsync(ctx, object, std::move(synced));
  }
  ctx.events->ObjectSynced(ctx, object.id);
  ASSIGN_OR_RETURN(int64_t cleared, ClearSynced(ctx, before, object.id));
  cleared_ += cleared;
  // Model: SyncClearDirty.
  ctx.events->SyncCleared(ctx);
  return absl::OkStatus();
}

absl::Status SyncPoint::NoteFailedFsync(Context &ctx, const DirtyObject &object,
                                        absl::Status failed) {
  if (object.needs != DirtyNeeds::kWritten) return failed;
  LOG(WARNING) << "sync point: the data of inode " << object.id
               << " could not be written; its row stays dirty until the "
                  "backing filesystem is mounted anew: "
               << failed;
  file_failure_ = std::move(failed);
  return MarkSyncFailed(ctx, object.id);
}

}  // namespace dcfs
