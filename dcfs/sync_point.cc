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

// About how many rows one step looks at, and at most clears: requests wait.
constexpr int kLooksPerStep = 256;

}  // namespace

absl::StatusOr<bool> SyncPoint::Step(Context &ctx) {
  // Before anything: an fsync that returns 0 after one that failed says
  // nothing, and only the mark tells.
  RETURN_IF_ERROR(RecordFailures(ctx));
  asked_backing_ = false;
  ASSIGN_OR_RETURN(bool more, LookOn(ctx));
  RETURN_IF_ERROR(ClearNewObjects(ctx));
  return more;
}

absl::StatusOr<bool> SyncPoint::LookOn(Context &ctx) {
  // Twice as many each time: a step that syncs the first row reads no more.
  int looked = 0;
  for (int most = 1; looked < kLooksPerStep && !asked_backing_; most *= 2) {
    ASSIGN_OR_RETURN(Looked found, Look(ctx, most));
    looked += most;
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

SyncPoint::Looked SyncPoint::GoOn() {
  after_ = 0;
  switch (part_) {
    case Part::kStart:
      part_ = Part::kChangedDirectories;
      return Looked::kPassedOne;
    case Part::kChangedDirectories:
      part_ = new_objects_ ? Part::kNewObjects : Part::kOthers;
      return Looked::kPassedOne;
    case Part::kNewObjects:
      part_ = Part::kOthers;
      return Looked::kPassedOne;
    case Part::kOthers:
      return Looked::kNothingLeft;
  }
}

SyncPoint::Looked SyncPoint::Pass(const DirtyRow &row) {
  after_ = row.id;
  return Looked::kPassedOne;
}

absl::StatusOr<SyncPoint::Looked> SyncPoint::Look(Context &ctx, int most) {
  if (part_ == Part::kStart) {
    began_ = BeginObjectSync(ctx);
    return GoOn();
  }
  ASSIGN_OR_RETURN(std::vector<DirtyRow> rows,
                   part_ == Part::kNewObjects
                       ? NextDirtyCovered(ctx, after_, most, began_.seq)
                       : NextDirty(ctx, after_, most));
  if (rows.empty()) return GoOn();
  Looked found = Looked::kPassedOne;
  for (const DirtyRow &row : rows) {
    ASSIGN_OR_RETURN(found, LookAt(ctx, row));
    if (found == Looked::kSynced || asked_backing_) break;
  }
  return found;
}

absl::StatusOr<SyncPoint::Looked> SyncPoint::LookAt(Context &ctx,
                                                    const DirtyRow &row) {
  bool directory = S_ISDIR(row.mode);
  bool created = row.needs == DirtyNeeds::kCreated;
  switch (part_) {
    case Part::kStart:
      break;
    case Part::kChangedDirectories:
      new_objects_ = new_objects_ || created;
      if (directory && !created) return LookAtDirectory(ctx, row);
      break;
    case Part::kNewObjects:
      if (row.covered) {
        covered_.push_back(row.id);
      } else if (directory) {
        return LookAtDirectory(ctx, row);
      }
      break;
    case Part::kOthers:
      if (!directory) return LookAtOther(ctx, row);
      break;
  }
  return Pass(row);
}

bool SyncPoint::Due(const DirtyRow &row) const {
  return row.needs != DirtyNeeds::kFailed &&
         row.seq <=
             (row.reason == DirtyReason::kAtime ? old_.atime : old_.mutation);
}

bool SyncPoint::OldChange(const DirtyRow &row) const {
  return row.reason == DirtyReason::kMutation && row.seq <= began_.seq;
}

absl::StatusOr<SyncPoint::Looked> SyncPoint::LookAtDirectory(
    Context &ctx, const DirtyRow &row) {
  std::optional<DirtyRow> turn;
  if (Due(row)) {
    ASSIGN_OR_RETURN(turn, TopDirty(ctx, row));
  }
  if (!turn.has_value()) {
    directory_left_ = directory_left_ || OldChange(row);
    return Pass(row);
  }
  ASSIGN_OR_RETURN(bool cleared, Sync(ctx, *turn));
  if (!cleared) failed_.insert(turn->id);
  // A directory above it went first: it is looked at again after.
  if (turn->id != row.id) return Looked::kSynced;
  directory_left_ = directory_left_ || (!cleared && OldChange(row));
  after_ = row.id;
  return Looked::kSynced;
}

absl::StatusOr<SyncPoint::Looked> SyncPoint::LookAtOther(Context &ctx,
                                                         const DirtyRow &row) {
  bool can = Due(row) && !Kept(ctx, row.id);
  // (A mode of 0: a row that outlived its inode.)
  if (can && row.mode != 0) {
    can = S_ISREG(row.mode);
    if (can) {
      ASSIGN_OR_RETURN(can, FileNameDurable(ctx, row.id));
    }
  }
  if (!can) return Pass(row);
  after_ = row.id;
  RETURN_IF_ERROR(Sync(ctx, row).status());
  return Looked::kSynced;
}

absl::Status SyncPoint::ClearNewObjects(Context &ctx) {
  if (covered_.empty()) return absl::OkStatus();
  Scope scope(*ctx.events, ctx, &ProtocolEvents::SyncBegin,
              &ProtocolEvents::SyncEnd);
  ctx.events->NewObjectsCovered(ctx, covered_);
  RETURN_IF_ERROR(scope.Finish(ClearCovered(ctx, covered_)));
  cleared_ += static_cast<int64_t>(covered_.size());
  covered_.clear();
  // Model: SyncClearDirty.
  ctx.events->SyncCleared(ctx);
  return absl::OkStatus();
}

bool SyncPoint::NameDurable(const Context &ctx, InodeId id,
                            uint64_t dirty_since) const {
  if (dirty_since == 0) return true;
  // (formal/writeback.tla, Tag.) CanFill: no change of `id` has begun or ended
  // since the point began, a rename or a link among them.
  return dirty_since > began_.seq && CanFill(ctx, began_.fills, id);
}

absl::StatusOr<bool> SyncPoint::FileNameDurable(Context &ctx,
                                                InodeId id) const {
  ASSIGN_OR_RETURN(Holders holders, HoldersOf(ctx, id));
  if (holders.known) return NameDurable(ctx, id, holders.dirty_since);
  // One that dcfs knows no name of may be in any directory (KnownToHold): the
  // names all of them had as the point began, no later one of the file's.
  return !directory_left_ && CanFill(ctx, began_.fills, id);
}

absl::StatusOr<InodeId> SyncPoint::Above(Context &ctx, InodeId directory) {
  ASSIGN_OR_RETURN(std::optional<InodeId> known,
                   CachedParentOf(ctx, directory));
  if (known.has_value()) return *known;
  // A start after a crash forgets the names of the directories the run had
  // changed, all of them, and each would wait for another: its ".." says.
  asked_backing_ = true;
  return ParentOf(ctx, directory, std::nullopt);
}

absl::StatusOr<std::optional<DirtyRow>> SyncPoint::TopDirty(
    Context &ctx, const DirtyRow &directory) {
  if (failed_.contains(directory.id)) return std::nullopt;
  DirtyRow top = directory;
  // The tree has no loop, but a damaged cache's names may.
  absl::flat_hash_set<InodeId> climbed = {directory.id};
  while (top.id != kRootInode) {
    absl::StatusOr<InodeId> above = Above(ctx, top.id);
    if (!above.ok()) {
      // (Gone: ParentOf has forgotten it, as in FsyncAndClear.)
      if (StatusToErrno(above.status()) != ESTALE) {
        NoteFailure(top.id, above.status());
      }
      return std::nullopt;
    }
    ASSIGN_OR_RETURN(uint64_t since, DirtySince(ctx, *above));
    if (NameDurable(ctx, top.id, since)) break;
    // Not old enough yet, or moved during the point; or failed already.
    if (since > old_.mutation || since > began_.seq ||
        failed_.contains(*above) || !climbed.insert(*above).second) {
      return std::nullopt;
    }
    top = {.id = *above, .mode = S_IFDIR, .seq = since};
  }
  return top;
}

absl::StatusOr<bool> SyncPoint::Sync(Context &ctx, const DirtyRow &object) {
  // A row that outlived its inode stands for nothing: the cache holds nothing
  // about it, and its names were its directories' rows'.
  if (object.mode == 0) {
    ASSIGN_OR_RETURN(bool cleared,
                     ClearSynced(ctx, BeginObjectSync(ctx), object.id));
    if (cleared) ++cleared_;
    return cleared;
  }
  Scope scope(*ctx.events, ctx, &ProtocolEvents::SyncBegin,
              &ProtocolEvents::SyncEnd);
  return scope.Finish(FsyncAndClear(ctx, object));
}

absl::StatusOr<bool> SyncPoint::FsyncAndClear(Context &ctx,
                                              const DirtyRow &object) {
  absl::StatusOr<FileDescriptor> fd =
      OpenNode(ctx, object.id,
               O_RDONLY | O_NONBLOCK | O_NOFOLLOW |
                   (S_ISDIR(object.mode) ? O_DIRECTORY : 0));
  if (!fd.ok()) {
    // The object is gone, and OpenNode has forgotten its row in `inodes`: the
    // next point finds the dirty row alone.
    if (StatusToErrno(fd.status()) == ESTALE) return false;
    NoteFailure(object.id, fd.status());
    RETURN_IF_ERROR(CheckStillRunning(ctx));
    return false;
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
    return false;
  }
  ctx.events->ObjectSynced(ctx, object.id);
  ASSIGN_OR_RETURN(bool cleared, ClearSynced(ctx, before, object.id));
  if (cleared) ++cleared_;
  // Model: SyncClearDirty.
  ctx.events->SyncCleared(ctx);
  return cleared;
}

void SyncPoint::NoteFailure(InodeId id, absl::Status failed) {
  object_failure_ = absl::StatusBuilder(std::move(failed)) << "inode " << id;
}

}  // namespace dcfs
