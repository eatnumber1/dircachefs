// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/sync_point.h"

#include <asm-generic/errno.h>
#include <fcntl.h>
#include <sys/stat.h>

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_set.h"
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

// How many rows one step looks at, past those that have to wait, and how many
// new objects' rows it clears: requests wait for a step.
constexpr int kLooksPerStep = 256;
constexpr int64_t kNewObjectsPerStep = 1024;

}  // namespace

absl::StatusOr<bool> SyncPoint::Step(Context &ctx) {
  // Before anything: an fsync that returns 0 after one that failed says
  // nothing, and only the mark tells.
  RETURN_IF_ERROR(RecordFailures(ctx));
  for (int looked = 0; looked < kLooksPerStep; ++looked) {
    ASSIGN_OR_RETURN(Looked found, Look(ctx));
    switch (found) {
      case Looked::kNothingLeft:
        return false;
      case Looked::kSynced:
        return true;
      case Looked::kPassedOne:
        break;
    }
  }
  return true;
}

void SyncPoint::GoOnTo(Part part) {
  part_ = part;
  after_ = 0;
}

absl::StatusOr<SyncPoint::Looked> SyncPoint::Look(Context &ctx) {
  Looked found = Looked::kNothingLeft;
  Part next = Part::kOthers;
  switch (part_) {
    case Part::kStart:
      began_ = BeginObjectSync(ctx);
      next = Part::kChangedDirectories;
      break;
    case Part::kChangedDirectories: {
      ASSIGN_OR_RETURN(found, LookFor(ctx, DirtyKind::kChangedDirectory));
      next = Part::kNewObjects;
      break;
    }
    case Part::kNewObjects: {
      ASSIGN_OR_RETURN(found, ClearNewObjects(ctx));
      next = Part::kNewDirectories;
      break;
    }
    case Part::kNewDirectories: {
      ASSIGN_OR_RETURN(found, LookFor(ctx, DirtyKind::kDirectory));
      break;
    }
    case Part::kOthers:
      return LookFor(ctx, DirtyKind::kOther);
  }
  if (found != Looked::kNothingLeft) return found;
  GoOnTo(next);
  return Looked::kPassedOne;
}

absl::StatusOr<SyncPoint::Looked> SyncPoint::LookFor(Context &ctx,
                                                     DirtyKind kind) {
  ASSIGN_OR_RETURN(std::optional<DirtyObject> next,
                   NextDirty(ctx, kind, after_, old_));
  if (!next.has_value()) return Looked::kNothingLeft;
  ASSIGN_OR_RETURN(std::optional<DirtyObject> turn, Turn(ctx, *next));
  if (!turn.has_value()) {
    after_ = next->id;
    return Looked::kPassedOne;
  }
  // A directory above it goes first: it is looked at again after.
  if (turn->id == next->id) after_ = next->id;
  RETURN_IF_ERROR(Sync(ctx, *turn));
  return Looked::kSynced;
}

absl::StatusOr<SyncPoint::Looked> SyncPoint::ClearNewObjects(Context &ctx) {
  ASSIGN_OR_RETURN(std::vector<InodeId> covered,
                   ListCoveredNew(ctx, after_, began_, kNewObjectsPerStep));
  if (covered.empty()) return Looked::kNothingLeft;
  after_ = covered.back();
  Scope scope(*ctx.events, ctx, &ProtocolEvents::SyncBegin,
              &ProtocolEvents::SyncEnd);
  ctx.events->NewObjectsCovered(ctx, covered);
  RETURN_IF_ERROR(scope.Finish(ClearCovered(ctx, covered)));
  cleared_ += static_cast<int64_t>(covered.size());
  // Model: SyncClearDirty.
  ctx.events->SyncCleared(ctx);
  return Looked::kSynced;
}

bool SyncPoint::NameDurable(const Context &ctx, InodeId id,
                            uint64_t dirty_since) const {
  if (dirty_since == 0) return true;
  // (formal/writeback.tla, Tag.) CanFill: no change of `id` has begun or ended
  // since the point began, a rename or a link among them.
  return dirty_since > began_.seq && CanFill(ctx, began_.fills, id);
}

absl::StatusOr<std::optional<DirtyObject>> SyncPoint::Turn(
    Context &ctx, const DirtyObject &object) {
  if (Kept(ctx, object.id)) return std::nullopt;
  // A row that outlived its inode.
  if (object.mode == 0) return object;
  if (S_ISDIR(object.mode)) return TopDirty(ctx, object);
  if (!S_ISREG(object.mode)) return std::nullopt;
  ASSIGN_OR_RETURN(Holders holders, HoldersOf(ctx, object.id));
  uint64_t since = holders.dirty_since;
  if (!holders.known) {
    // One that dcfs knows no name of may be in any directory (KnownToHold).
    if (!asked_directories_) {
      ASSIGN_OR_RETURN(directories_dirty_since_, OldestDirtyDirectory(ctx));
      asked_directories_ = true;
    }
    since = directories_dirty_since_;
  }
  if (!NameDurable(ctx, object.id, since)) return std::nullopt;
  return object;
}

absl::StatusOr<std::optional<DirtyObject>> SyncPoint::TopDirty(
    Context &ctx, const DirtyObject &directory) {
  if (tried_.contains(directory.id)) return std::nullopt;
  DirtyObject top = directory;
  // The tree has no loop, but a damaged cache's names may.
  absl::flat_hash_set<InodeId> climbed = {directory.id};
  while (top.id != kRootInode) {
    // Its ".." where the cache does not know: a start after a crash forgets
    // the names of the directories the run had changed, all of them, and each
    // would wait for another.
    absl::StatusOr<InodeId> parent = ParentOf(ctx, top.id, std::nullopt);
    if (!parent.ok()) {
      // (Gone: ParentOf has forgotten it, as in FsyncAndClear.)
      if (StatusToErrno(parent.status()) != ESTALE) {
        NoteFailure(top.id, parent.status());
      }
      return std::nullopt;
    }
    ASSIGN_OR_RETURN(uint64_t since, DirtySince(ctx, *parent));
    if (NameDurable(ctx, top.id, since)) break;
    // Not old enough yet, or moved during the point; or tried already.
    if (since > old_.mutation || since > began_.seq ||
        tried_.contains(*parent) || !climbed.insert(*parent).second) {
      return std::nullopt;
    }
    top = {.id = *parent, .mode = S_IFDIR, .needs = DirtyNeeds::kChanged};
  }
  return top;
}

absl::Status SyncPoint::Sync(Context &ctx, const DirtyObject &object) {
  // A row that outlived its inode stands for nothing: the cache holds nothing
  // about it, and its names were its directories' rows'.
  if (object.mode == 0) {
    ASSIGN_OR_RETURN(bool cleared,
                     ClearSynced(ctx, BeginObjectSync(ctx), object.id));
    if (cleared) ++cleared_;
    return absl::OkStatus();
  }
  if (S_ISDIR(object.mode)) tried_.insert(object.id);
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
    NoteFailure(object.id, fd.status());
    return CheckStillRunning(ctx);
  }
  ObjectSnapshot before = BeginObjectSync(ctx);
  // Model: the sync request's first step (S1From).
  ctx.events->ObjectSyncing(ctx, object.id);
  ctx.NoteBackingCall("fsync");
  ctx.events->BackingCall(ctx, "fsync", absl::SourceLocation::current());
  absl::Status synced = FsyncFd(*fd, /*datasync=*/false);
  if (!synced.ok() && object.needs == DirtyNeeds::kWritten) {
    LOG(WARNING) << "sync point: the data of inode " << object.id
                 << " could not be written; its row stays dirty until the "
                    "machine starts again: "
                 << synced;
    RETURN_IF_ERROR(MarkSyncFailed(ctx, object.id));
  }
  // After the fsync, not before: the filesystem may stop between the two.
  RETURN_IF_ERROR(CheckStillRunning(ctx));
  // (One read-only from the start has nothing to make durable, and may have no
  // fsync of a directory: erofs says EINVAL.)
  if (!synced.ok() && !ctx.source_read_only_at_start) {
    NoteFailure(object.id, std::move(synced));
    return absl::OkStatus();
  }
  ctx.events->ObjectSynced(ctx, object.id);
  ASSIGN_OR_RETURN(bool cleared, ClearSynced(ctx, before, object.id));
  if (cleared) ++cleared_;
  // Model: SyncClearDirty.
  ctx.events->SyncCleared(ctx);
  return absl::OkStatus();
}

void SyncPoint::NoteFailure(InodeId id, absl::Status failed) {
  object_failure_ = absl::StatusBuilder(std::move(failed)) << "inode " << id;
}

}  // namespace dcfs
