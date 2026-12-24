// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/sync_point.h"

#include <asm-generic/errno.h>
#include <fcntl.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/types/source_location.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/context.h"
#include "dcfs/fd.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/status.h"

namespace dcfs {
namespace {

// Whether a failed sync of `object` may be the kernel's word on data it could
// not write, which it says once: with any errno, the block layer's many among
// them (lib/errseq.c, block/blk-core.c:blk_errors, Linux v6.18).
bool MayTellOfData(const DirtyRow &object) {
  return object.needs == DirtyNeeds::kWritten || S_ISREG(object.mode);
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
  RETURN_IF_ERROR(ClearCoveredObjects(ctx));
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

SyncPoint::Part SyncPoint::NextPart(SyncScheme scheme) const {
  switch (part_) {
    case Part::kStart:
      return scheme == SyncScheme::kOneCommit ||
                     scheme == SyncScheme::kOneCommitProvedLater
                 ? Part::kWriteOut
                 : Part::kChangedDirectories;
    case Part::kChangedDirectories:
      return new_objects_ ? Part::kNewObjects : Part::kOthers;
    case Part::kNewObjects:
      return Part::kOthers;
    case Part::kWriteOut:
      // With nothing due, no commit: it would write what other programs have
      // changed.
      return due_ ? Part::kCommit : Part::kEnd;
    case Part::kCommit:
      return scheme == SyncScheme::kOneCommit ? Part::kWrittenFiles
                                              : Part::kProof;
    case Part::kWrittenFiles:
      return Part::kVerdict;
    case Part::kVerdict:
    case Part::kProof:
      return Part::kCommitted;
    case Part::kOthers:
    case Part::kCommitted:
    case Part::kEnd:
      return Part::kEnd;
  }
}

SyncPoint::Looked SyncPoint::GoOn(const Context &ctx) {
  after_ = 0;
  part_ = NextPart(ctx.filesystem.sync_scheme);
  return part_ == Part::kEnd ? Looked::kNothingLeft : Looked::kPassedOne;
}

SyncPoint::Looked SyncPoint::Pass(const DirtyRow &row) {
  after_ = row.id;
  return Looked::kPassedOne;
}

absl::StatusOr<SyncPoint::Looked> SyncPoint::Look(Context &ctx, int most) {
  switch (part_) {
    case Part::kStart:
      began_ = BeginObjectSync(ctx);
      walked_from_ = began_;
      changes_ = ctx.dirty.changes;
      times_held_back_ = LookForHeldTimes(ctx);
      return GoOn(ctx);
    case Part::kCommit:
      // Everything there is now is in this commit, or an earlier one.
      began_ = BeginObjectSync(ctx);
      RETURN_IF_ERROR(CommitAll(ctx));
      committed_at_ = BeginFill(ctx);
      // Whatever it waited for, this commit covers too.
      unproved_ = nullptr;
      GoOn(ctx);
      return Looked::kSynced;
    case Part::kVerdict:
      RETURN_IF_ERROR(FilesystemHasNotFailed(ctx));
      GoOn(ctx);
      return Looked::kSynced;
    case Part::kProof:
      return Proved(ctx) ? GoOn(ctx) : Looked::kNothingLeft;
    case Part::kEnd:
      return Looked::kNothingLeft;
    case Part::kChangedDirectories:
    case Part::kNewObjects:
    case Part::kOthers:
    case Part::kWriteOut:
    case Part::kWrittenFiles:
    case Part::kCommitted:
      break;
  }
  ASSIGN_OR_RETURN(DirtyStretch stretch, StretchPast(ctx, after_, most));
  if (part_ == Part::kChangedDirectories && !new_objects_) {
    ASSIGN_OR_RETURN(new_objects_, HasNewObject(ctx, stretch));
  }
  if (part_ == Part::kNewObjects) {
    RETURN_IF_ERROR(ClearNewObjects(ctx, stretch));
  }
  ASSIGN_OR_RETURN(std::vector<DirtyRow> rows,
                   NextDirty(ctx, stretch, KindOfPart()));
  for (const DirtyRow &row : rows) {
    ASSIGN_OR_RETURN(Looked found, LookAt(ctx, row));
    if (found == Looked::kSynced || asked_backing_) return found;
  }
  if (stretch.is_the_rest) return GoOn(ctx);
  after_ = stretch.last;
  return Looked::kPassedOne;
}

DirtyKind SyncPoint::KindOfPart() const {
  switch (part_) {
    case Part::kChangedDirectories:
      return DirtyKind::kChangedDirectories;
    case Part::kNewObjects:
      return DirtyKind::kDirectories;
    case Part::kOthers:
      return DirtyKind::kOthers;
    case Part::kWriteOut:
      return due_ && !times_held_back_ ? DirtyKind::kWritten : DirtyKind::kAll;
    case Part::kWrittenFiles:
      return DirtyKind::kWritten;
    case Part::kCommitted:
    case Part::kStart:
    case Part::kCommit:
    case Part::kVerdict:
    case Part::kProof:
    case Part::kEnd:
      return DirtyKind::kAll;
  }
}

absl::StatusOr<SyncPoint::Looked> SyncPoint::LookAt(Context &ctx,
                                                    const DirtyRow &row) {
  switch (part_) {
    case Part::kChangedDirectories:
    case Part::kNewObjects:
      return LookAtDirectory(ctx, row);
    case Part::kOthers:
      return LookAtOther(ctx, row);
    case Part::kWriteOut:
      return WriteOut(ctx, row);
    case Part::kWrittenFiles:
      return SyncWritten(ctx, row);
    case Part::kCommitted:
      if (Committed(ctx, row)) covered_.push_back(row.id);
      return Pass(row);
    case Part::kStart:
    case Part::kCommit:
    case Part::kVerdict:
    case Part::kProof:
    case Part::kEnd:
      return Pass(row);
  }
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
  bool can = Due(row) && !IsKept(ctx, row.id);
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

bool SyncPoint::NeedsOwnFsync(const DirtyRow &row) const {
  return row.needs == DirtyNeeds::kWritten ||
         (times_held_back_ && S_ISREG(row.mode));
}

void SyncPoint::NoteLeft(const DirtyRow &row) {
  OldestDirty &left = NeedsOwnFsync(row) ? left_written_ : left_others_;
  uint64_t &seq =
      row.reason == DirtyReason::kAtime ? left.atime : left.mutation;
  if (seq == 0 || row.seq < seq) seq = row.seq;
}

absl::StatusOr<OldestDirty> SyncPoint::Left(Context &ctx) const {
  auto older = [](const OldestDirty &a, const OldestDirty &b) {
    auto of = [](uint64_t x, uint64_t y) {
      return x == 0 || y == 0 ? std::max(x, y) : std::min(x, y);
    };
    return OldestDirty{.mutation = of(a.mutation, b.mutation),
                       .atime = of(a.atime, b.atime)};
  };
  // Those made since the walk began, by requests served meanwhile.
  ASSIGN_OR_RETURN(OldestDirty left,
                   FindOldestDirty(ctx, {.mutation = walked_from_.seq,
                                         .atime = walked_from_.seq}));
  left = older(left, left_written_);
  // (A commit covered the others, however young.)
  return due_ ? left : older(left, left_others_);
}

absl::StatusOr<SyncPoint::Looked> SyncPoint::WriteOut(Context &ctx,
                                                      const DirtyRow &row) {
  // One that an earlier commit covered, and that waits for its proof.
  if (unproved_ != nullptr && unproved_->Committed(ctx, row)) return Pass(row);
  bool due = Due(row) && !IsKept(ctx, row.id);
  if (due && row.mode == 0) {
    // A row that outlived its inode stands for nothing.
    covered_.push_back(row.id);
    return Pass(row);
  }
  due_ = due_ || due;
  if (!due && !IsKept(ctx, row.id)) NoteLeft(row);
  if (!NeedsOwnFsync(row)) return Pass(row);
  if (!due || !S_ISREG(row.mode)) {
    failed_.insert(row.id);
    return Pass(row);
  }
  after_ = row.id;
  ASSIGN_OR_RETURN(bool written, WriteData(ctx, row));
  if (!written) {
    failed_.insert(row.id);
  }
  return Looked::kSynced;
}

absl::StatusOr<bool> SyncPoint::WriteData(Context &ctx, const DirtyRow &row) {
  // (A time held back needs the file's own fsync, which writes its data too.)
  bool fsyncs = times_held_back_;
  std::string_view call = fsyncs ? "fsync" : "sync_file_range";
  return Try(ctx, row, [&](const FileDescriptor &fd) {
    ctx.NoteBackingCall(call);
    ctx.events->BackingCall(ctx, call, absl::SourceLocation::current());
    return fsyncs ? FsyncFd(fd, /*datasync=*/false) : BackingWriteOut(fd);
  });
}

absl::StatusOr<SyncPoint::Looked> SyncPoint::SyncWritten(Context &ctx,
                                                         const DirtyRow &row) {
  if (!Committed(ctx, row) || !S_ISREG(row.mode)) {
    // Not fsynced, whatever becomes of what kept it from that meanwhile.
    failed_.insert(row.id);
    return Pass(row);
  }
  after_ = row.id;
  Scope scope(*ctx.events, ctx, &ProtocolEvents::SyncBegin,
              &ProtocolEvents::SyncEnd);
  // The commit may have come before the end of the file's writeback had put its
  // size in a transaction (fs/btrfs/extent_io.c:end_bbio_data_write, Linux
  // v6.18). Its fsync waits for that; it logs nothing if the commit had it.
  ASSIGN_OR_RETURN(
      bool synced, scope.Finish(Try(ctx, row, [&](const FileDescriptor &fd) {
        ctx.events->ObjectSyncing(ctx, row.id);
        ctx.NoteBackingCall("fsync");
        ctx.events->BackingCall(ctx, "fsync", absl::SourceLocation::current());
        return FsyncFd(fd, /*datasync=*/false);
      })));
  if (!synced) failed_.insert(row.id);
  return Looked::kSynced;
}

bool SyncPoint::Committed(const Context &ctx, const DirtyRow &row) const {
  return row.needs != DirtyNeeds::kFailed && row.seq <= began_.seq &&
         !IsKept(ctx, row.id) && !failed_.contains(row.id) &&
         CanFill(ctx, began_.fills, row.id);
}

absl::Status SyncPoint::ClearNewObjects(Context &ctx,
                                        const DirtyStretch &stretch) {
  ASSIGN_OR_RETURN(std::vector<InodeId> covered,
                   ListCoveredNew(ctx, stretch, began_.seq));
  if (covered.empty()) return absl::OkStatus();
  Scope scope(*ctx.events, ctx, &ProtocolEvents::SyncBegin,
              &ProtocolEvents::SyncEnd);
  ctx.events->ObjectsCovered(ctx, covered);
  RETURN_IF_ERROR(
      scope.Finish(ClearCoveredNew(ctx, stretch, began_.seq, covered)));
  cleared_ += static_cast<int64_t>(covered.size());
  // Model: SyncClearDirty.
  ctx.events->SyncCleared(ctx);
  return absl::OkStatus();
}

absl::Status SyncPoint::ClearCoveredObjects(Context &ctx) {
  if (covered_.empty()) return absl::OkStatus();
  Scope scope(*ctx.events, ctx, &ProtocolEvents::SyncBegin,
              &ProtocolEvents::SyncEnd);
  ctx.events->ObjectsCovered(ctx, covered_);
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

absl::StatusOr<bool> SyncPoint::Try(
    Context &ctx, const DirtyRow &object,
    absl::FunctionRef<absl::Status(const FileDescriptor &)> sync) {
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
  absl::Status synced = sync(*fd);
  if (!synced.ok() && MayTellOfData(object)) {
    LOG(WARNING) << "sync point: the data of inode " << object.id
                 << " could not be written; its row stays dirty until the "
                    "machine starts again: "
                 << synced;
    RETURN_IF_ERROR(MarkSyncFailed(ctx, object.id, StatusToErrno(synced)));
  }
  // After the call, not before: the filesystem may stop between the two.
  RETURN_IF_ERROR(CheckStillRunning(ctx));
  // (One read-only from the start has nothing to make durable, and may have no
  // fsync of a directory: erofs says EINVAL.)
  if (synced.ok() || ctx.source_read_only_at_start) return true;
  NoteFailure(object.id, std::move(synced));
  return false;
}

absl::StatusOr<bool> SyncPoint::FsyncAndClear(Context &ctx,
                                              const DirtyRow &object) {
  ObjectSnapshot before = BeginObjectSync(ctx);
  ASSIGN_OR_RETURN(bool synced, Try(ctx, object, [&](const FileDescriptor &fd) {
                     // Model: the sync request's first step (S1From).
                     ctx.events->ObjectSyncing(ctx, object.id);
                     ctx.NoteBackingCall("fsync");
                     ctx.events->BackingCall(ctx, "fsync",
                                             absl::SourceLocation::current());
                     return FsyncFd(fd, /*datasync=*/false);
                   }));
  if (!synced) return false;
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
