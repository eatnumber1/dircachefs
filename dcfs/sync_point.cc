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

#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/container/flat_hash_set.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/types/source_location.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/disk_wait.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"

namespace dcfs {
namespace {

// About how many rows one step looks at, and at most clears: requests wait.
constexpr int kLooksPerStep = 256;

}  // namespace

absl::StatusOr<bool> SyncPoint::Step(Context &ctx, Request &request,
                                     const SyncPoint *absl_nullable unproved) {
  // Before anything: an fsync that returns 0 after one that failed says
  // nothing, and only the mark tells.
  RETURN_IF_ERROR(RecordFailures(ctx));
  asked_backing_ = false;
  ASSIGN_OR_RETURN(bool more, LookOn(ctx, request, unproved));
  RETURN_IF_ERROR(ClearCoveredObjects(ctx));
  return more;
}

absl::StatusOr<bool> SyncPoint::LookOn(
    Context &ctx, Request &request, const SyncPoint *absl_nullable unproved) {
  // Twice as many each time: a step that syncs the first row reads no more.
  int looked = 0;
  for (int most = 1; looked < kLooksPerStep && !asked_backing_; most *= 2) {
    ASSIGN_OR_RETURN(Looked found, Look(ctx, request, unproved, most));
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

SyncPoint::Looked SyncPoint::GoTo(Part next) {
  after_ = 0;
  part_ = next;
  return part_ == Part::kEnd ? Looked::kNothingLeft : Looked::kPassedOne;
}

SyncPoint::Looked SyncPoint::Pass(const DirtyRow &row) {
  after_ = row.id;
  return Looked::kPassedOne;
}

SyncPoint::Part SyncPoint::Begin(Context &ctx) {
  began_ = BeginObjectSync(ctx);
  walked_from_ = began_;
  changes_ = ctx.dirty.changes;
  times_held_back_ = LookForHeldTimes(ctx);
  SyncScheme scheme = ctx.filesystem.sync_scheme;
  return scheme == SyncScheme::kOneCommit ||
                 scheme == SyncScheme::kOneCommitProvedLater
             ? Part::kWriteOut
             : Part::kChangedDirectories;
}

absl::StatusOr<SyncPoint::Looked> SyncPoint::Commit(Context &ctx,
                                                    Request &request) {
  // Everything there is now is in this commit, or an earlier one.
  began_ = BeginObjectSync(ctx);
  RETURN_IF_ERROR(CommitAll(ctx, request));
  committed_at_ = BeginFill(ctx);
  // Whatever it waited for, this commit covers too.
  beside_unproved_ = false;
  GoTo(ctx.filesystem.sync_scheme == SyncScheme::kOneCommit
           ? Part::kWrittenFiles
           : Part::kProof);
  return Looked::kSynced;
}

absl::StatusOr<SyncPoint::Looked> SyncPoint::Look(
    Context &ctx, Request &request, const SyncPoint *absl_nullable unproved,
    int most) {
  absl::StatusOr<Looked> found = Looked::kNothingLeft;
  Part next = Part::kEnd;
  auto look_at_directory = [&](const DirtyRow &row)
                               ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
                                 return LookAtDirectory(ctx, request, row);
                               };
  switch (part_) {
    case Part::kStart:
      next = Begin(ctx);
      break;
    case Part::kChangedDirectories:
      found = Walk(ctx, most, DirtyKind::kChangedDirectories,
                   LookAtRow(look_at_directory));
      next = new_objects_ ? Part::kNewObjects : Part::kOthers;
      break;
    case Part::kNewObjects:
      found = Walk(ctx, most, DirtyKind::kDirectories,
                   LookAtRow(look_at_directory));
      next = Part::kOthers;
      break;
    case Part::kOthers:
      found =
          Walk(ctx, most, DirtyKind::kOthers,
               LookAtRow([&](const DirtyRow &row)
                             ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
                               return LookAtOther(ctx, request, row);
                             }));
      if (!fsynced_.empty()) next = Part::kSyncfs;
      break;
    case Part::kSyncfs:
      RETURN_IF_ERROR(SyncfsAfterFsyncs(ctx, request));
      GoTo(Part::kFsyncedFiles);
      return Looked::kSynced;
    case Part::kFsyncedFiles:
      found = Walk(ctx, most, DirtyKind::kOthers,
                   LookAtRow([&](const DirtyRow &row) {
                     return LookAtFsynced(ctx, request, row);
                   }));
      break;
    case Part::kWriteOut:
      found = Walk(
          ctx, most,
          due_ && !times_held_back_ ? DirtyKind::kWritten : DirtyKind::kAll,
          LookAtRow([&](const DirtyRow &row)
                        ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
                          return WriteOut(ctx, request, unproved, row);
                        }));
      // With nothing due, no commit: it would write what other programs have
      // changed.
      if (due_) next = Part::kCommit;
      break;
    case Part::kCommit:
      return Commit(ctx, request);
    case Part::kWrittenFiles:
      found =
          Walk(ctx, most, DirtyKind::kWritten,
               LookAtRow([&](const DirtyRow &row)
                             ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
                               return SyncWritten(ctx, request, row);
                             }));
      next = Part::kVerdict;
      break;
    case Part::kVerdict:
      RETURN_IF_ERROR(FilesystemHasNotFailed(ctx, request));
      GoTo(Part::kCommitted);
      return Looked::kSynced;
    case Part::kProof:
      if (!Proved(ctx)) return Looked::kNothingLeft;
      next = Part::kCommitted;
      break;
    case Part::kCommitted:
      found =
          Walk(ctx, most, DirtyKind::kAll, LookAtRow([&](const DirtyRow &row) {
                 return LookAtCommitted(ctx, request, row);
               }));
      break;
    case Part::kEnd:
      break;
  }
  // The part goes on, or it has come to its end.
  if (!found.ok() || *found != Looked::kNothingLeft) return found;
  return GoTo(next);
}

absl::StatusOr<SyncPoint::Looked> SyncPoint::Walk(Context &ctx, int most,
                                                  DirtyKind kind,
                                                  LookAtRow look) {
  // (The rows of a stretch are read whole first: `look` may change them.)
  ASSIGN_OR_RETURN(DirtyStretch stretch, StretchPast(ctx, after_, most));
  if (part_ == Part::kChangedDirectories && !new_objects_) {
    ASSIGN_OR_RETURN(new_objects_, HasNewObject(ctx, stretch));
  }
  if (part_ == Part::kNewObjects && ctx.filesystem.name_brings_object) {
    RETURN_IF_ERROR(ClearNewObjects(ctx, stretch));
  }
  ASSIGN_OR_RETURN(std::vector<DirtyRow> rows, NextDirty(ctx, stretch, kind));
  for (const DirtyRow &row : rows) {
    ASSIGN_OR_RETURN(Looked found, look(row));
    if (found == Looked::kSynced || asked_backing_) return found;
  }
  if (stretch.is_the_rest) return Looked::kNothingLeft;
  after_ = stretch.last;
  return Looked::kPassedOne;
}

absl::StatusOr<SyncPoint::Looked> SyncPoint::LookAtCommitted(
    Context &ctx, Request &, const DirtyRow &row) {
  if (Committed(ctx, row)) covered_.push_back(row.id);
  return Pass(row);
}

absl::StatusOr<SyncPoint::Looked> SyncPoint::LookAtFsynced(
    Context &ctx, Request &, const DirtyRow &row) {
  if (fsynced_.contains(row.id) && Committed(ctx, row)) {
    covered_.push_back(row.id);
  }
  return Pass(row);
}

bool SyncPoint::Due(const DirtyRow &row) const {
  return row.needs != DirtyNeeds::kFailed &&
         row.seq <=
             (row.reason == DirtyReason::kAtime ? old_.atime : old_.mutation);
}

bool SyncPoint::OldChange(const DirtyRow &row) const {
  return row.reason == DirtyReason::kMutation &&
         (row.seq <= began_.seq || row.needs == DirtyNeeds::kFailed);
}

absl::StatusOr<SyncPoint::Looked> SyncPoint::LookAtDirectory(
    Context &ctx, Request &request, const DirtyRow &row) {
  std::optional<DirtyRow> turn;
  if (Due(row)) {
    ASSIGN_OR_RETURN(turn, TopDirty(ctx, request, row));
  }
  if (!turn.has_value()) {
    directory_left_ = directory_left_ || OldChange(row);
    return Pass(row);
  }
  RETURN_IF_ERROR(Sync(ctx, request, *turn).status());
  // Once a point. The walk comes to `row` again if it is still there: after
  // one above it, or to pass it.
  tried_.insert(turn->id);
  return Looked::kSynced;
}

absl::StatusOr<SyncPoint::Looked> SyncPoint::LookAtOther(Context &ctx,
                                                         Request &request,
                                                         const DirtyRow &row) {
  if (!Due(row) || IsKept(ctx, row.id)) return Pass(row);
  if (row.mode == 0) {
    // A row that outlived its inode stands for nothing: the cache holds nothing
    // about it, and its names were its directories' rows'.
    covered_.push_back(row.id);
    Pass(row);
    return Looked::kSynced;
  }
  if (!S_ISREG(row.mode)) return Pass(row);
  ASSIGN_OR_RETURN(bool named, FileNameDurable(ctx, row.id));
  Pass(row);
  if (!named) return Looked::kPassedOne;
  RETURN_IF_ERROR(Sync(ctx, request, row).status());
  return Looked::kSynced;
}

bool SyncPoint::NeedsOwnFsync(const DirtyRow &row) const {
  return S_ISREG(row.mode) &&
         (row.needs == DirtyNeeds::kWritten || times_held_back_);
}

void SyncPoint::NoteLeft(const DirtyRow &row) {
  // An unseen store's row makes no point run (schema.sql, dirty.reason).
  if (row.reason == DirtyReason::kStore) return;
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

absl::StatusOr<SyncPoint::Looked> SyncPoint::WriteOut(
    Context &ctx, Request &request, const SyncPoint *absl_nullable unproved,
    const DirtyRow &row) {
  // One that an earlier commit covered, and that waits for its proof.
  if (unproved != nullptr && unproved->Committed(ctx, row)) return Pass(row);
  bool due = Due(row) && !IsKept(ctx, row.id);
  if (due && row.mode == 0) {
    // A row that outlived its inode stands for nothing.
    covered_.push_back(row.id);
    return Pass(row);
  }
  due_ = due_ || due;
  if (!due && !IsKept(ctx, row.id)) NoteLeft(row);
  if (!NeedsOwnFsync(row)) return Pass(row);
  if (!due) {
    tried_.insert(row.id);
    return Pass(row);
  }
  after_ = row.id;
  ASSIGN_OR_RETURN(bool written, WriteData(ctx, request, row));
  if (!written) {
    tried_.insert(row.id);
  }
  return Looked::kSynced;
}

absl::StatusOr<bool> SyncPoint::WriteData(Context &ctx, Request &request,
                                          const DirtyRow &row) {
  // (A time held back needs the file's own fsync, which writes its data too.)
  bool fsyncs = times_held_back_;
  std::string_view call = fsyncs ? "fsync" : "sync_file_range";
  return Try(ctx, request, row,
             DiskRef<absl::Status(const FileDescriptor &)>(
                 [&](const FileDescriptor &fd)
                     ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
                       ctx.NoteBackingCall(request, call);
                       ctx.events->BackingCall(ctx, call,
                                               absl::SourceLocation::current());
                       return fsyncs ? FsyncFd(fd, /*datasync=*/false)
                                     : BackingWriteOut(fd);
                     }));
}

absl::StatusOr<SyncPoint::Looked> SyncPoint::SyncWritten(Context &ctx,
                                                         Request &request,
                                                         const DirtyRow &row) {
  if (!Committed(ctx, row)) {
    // Not fsynced, whatever becomes of what kept it from that meanwhile.
    tried_.insert(row.id);
    return Pass(row);
  }
  after_ = row.id;
  Scope scope(*ctx.events, ctx, &ProtocolEvents::SyncBegin,
              &ProtocolEvents::SyncEnd);
  // The commit may have come before the end of the file's writeback had put its
  // size in a transaction (fs/btrfs/extent_io.c:end_bbio_data_write, Linux
  // v6.18). Its fsync waits for that; it logs nothing if the commit had it.
  // Pinned: BtrfsAbortFactsTest.ACommitLeavesOutTheSizeOfAFileNotFsynced
  // Read, not pinned: the end of a writeback racing the commit.
  ASSIGN_OR_RETURN(
      bool synced,
      scope.Finish(Try(ctx, request, row,
                       DiskRef<absl::Status(const FileDescriptor &)>(
                           [&](const FileDescriptor &fd)
                               ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
                                 ctx.events->ObjectSyncing(ctx, row.id);
                                 ctx.NoteBackingCall(request, "fsync");
                                 ctx.events->BackingCall(
                                     ctx, "fsync",
                                     absl::SourceLocation::current());
                                 return FsyncFd(fd, /*datasync=*/false);
                               }))));
  if (!synced) tried_.insert(row.id);
  return Looked::kSynced;
}

bool SyncPoint::Committed(const Context &ctx, const DirtyRow &row) const {
  // (A walk of one commit meets no failed row: DirtyKind.)
  // Where a file's own call comes before the commit, what is written between
  // the two is in neither (row F3233): ext4's commit has the time of a write
  // but not its size (//test/qemu:kernel_facts_ext4_append_test). So nothing
  // may have changed the file since the walk began. (formal/writeback.tla,
  // ChangeEndsOwnCall.)
  bool own_call_first =
      ctx.filesystem.sync_scheme == SyncScheme::kOneCommitProvedLater &&
      NeedsOwnFsync(row);
  const ObjectSnapshot &since = own_call_first ? walked_from_ : began_;
  return row.seq <= began_.seq && !IsKept(ctx, row.id) &&
         !tried_.contains(row.id) && NoMutationSince(ctx, since.fills, row.id);
}

absl::Status SyncPoint::ClearNewObjects(Context &ctx,
                                        const DirtyStretch &stretch) {
  ASSIGN_OR_RETURN(std::vector<InodeId> covered,
                   ListCoveredNew(ctx, stretch, began_.seq));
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
  if (dirty_since == kFailedDirectory) return false;
  // (formal/writeback.tla, Tag.) NoMutationSince: no change of `id` has begun
  // or ended since the point began, a rename or a link among them.
  return dirty_since > began_.seq && NoMutationSince(ctx, began_.fills, id);
}

absl::StatusOr<bool> SyncPoint::FileNameDurable(Context &ctx,
                                                InodeId id) const {
  ASSIGN_OR_RETURN(Holders holders, HoldersOf(ctx, id));
  if (holders.known) return NameDurable(ctx, id, holders.dirty_since);
  // One that dcfs knows no name of may be in any directory (KnownToHold): the
  // names all of them had as the point began, no later one of the file's.
  return !directory_left_ && NoMutationSince(ctx, began_.fills, id);
}

absl::StatusOr<InodeId> SyncPoint::Above(Context &ctx, Request &request,
                                         InodeId directory) {
  ASSIGN_OR_RETURN(std::optional<InodeId> known,
                   CachedParentOf(ctx, directory));
  if (known.has_value()) return *known;
  // A start after a crash forgets the names of the directories the run had
  // changed, all of them, and each would wait for another: its ".." says.
  asked_backing_ = true;
  return ParentOf(ctx, request, directory, std::nullopt);
}

absl::StatusOr<std::optional<DirtyRow>> SyncPoint::TopDirty(
    Context &ctx, Request &request, const DirtyRow &directory) {
  if (tried_.contains(directory.id)) return std::nullopt;
  DirtyRow top = directory;
  // The tree has no loop, but a damaged cache's names may.
  absl::flat_hash_set<InodeId> climbed = {directory.id};
  while (top.id != kRootInode) {
    absl::StatusOr<InodeId> above = Above(ctx, request, top.id);
    if (!above.ok()) {
      // (Its handle reaches another object, so it is gone: OpenNode has
      // forgotten it, and the walk of the others finds its dirty row alone.)
      if (StatusToErrno(above.status()) != ESTALE ||
          MayBeGone(above.status())) {
        NoteFailure(top.id, above.status());
      }
      return std::nullopt;
    }
    ASSIGN_OR_RETURN(uint64_t since, DirtySince(ctx, *above));
    if (NameDurable(ctx, top.id, since)) break;
    // Not old enough yet, as is any change since the point began; or failed
    // already.
    if (since > old_.mutation || tried_.contains(*above) ||
        !climbed.insert(*above).second) {
      return std::nullopt;
    }
    top = {.id = *above, .mode = S_IFDIR, .seq = since};
  }
  return top;
}

absl::StatusOr<bool> SyncPoint::Sync(Context &ctx, Request &request,
                                     const DirtyRow &object) {
  Scope scope(*ctx.events, ctx, &ProtocolEvents::SyncBegin,
              &ProtocolEvents::SyncEnd);
  return scope.Finish(FsyncAndClear(ctx, request, object));
}

absl::StatusOr<bool> SyncPoint::Try(
    Context &ctx, Request &request, const DirtyRow &object,
    DiskRef<absl::Status(const FileDescriptor &)> sync) {
  absl::StatusOr<FileDescriptor> fd =
      OpenNode(ctx, request, object.id,
               O_RDONLY | O_NONBLOCK | O_NOFOLLOW |
                   (S_ISDIR(object.mode) ? O_DIRECTORY : 0));
  if (!fd.ok()) {
    // The object is gone, and OpenNode has forgotten its row in `inodes`: the
    // next point finds the dirty row alone.
    if (StatusToErrno(fd.status()) == ESTALE && !MayBeGone(fd.status())) {
      return false;
    }
    NoteFailure(object.id, fd.status());
    RETURN_IF_ERROR(CheckStillRunning(ctx, request));
    return false;
  }
  absl::Status synced = sync(*fd);
  if (!synced.ok() && (object.needs == DirtyNeeds::kWritten ||
                       FsyncTellsOnce(ctx, object.mode))) {
    LOG(WARNING) << "sync point: the data of inode " << object.id
                 << " could not be written; its row stays dirty until the "
                    "machine starts again: "
                 << synced;
    RETURN_IF_ERROR(MarkSyncFailed(ctx, object.id, StatusToErrno(synced)));
  }
  // After the call, not before: the filesystem may stop between the two.
  RETURN_IF_ERROR(CheckStillRunning(ctx, request));
  if (synced.ok()) return true;
  NoteFailure(object.id, std::move(synced));
  return false;
}

absl::StatusOr<bool> SyncPoint::FsyncAndClear(Context &ctx, Request &request,
                                              const DirtyRow &object) {
  ObjectSnapshot before = BeginObjectSync(ctx);
  ASSIGN_OR_RETURN(bool synced,
                   Try(ctx, request, object,
                       DiskRef<absl::Status(const FileDescriptor &)>(
                           [&](const FileDescriptor &fd)
                               ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
                                 // Model: the sync request's first step
                                 // (S1From).
                                 ctx.events->ObjectSyncing(ctx, object.id);
                                 ctx.NoteBackingCall(request, "fsync");
                                 ctx.events->BackingCall(
                                     ctx, "fsync",
                                     absl::SourceLocation::current());
                                 return FsyncFd(fd, /*datasync=*/false);
                               })));
  if (!synced) return false;
  if (ctx.filesystem.syncfs_leaves_commits && S_ISREG(object.mode)) {
    fsynced_.insert(object.id);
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
  if (MayBeGone(failed)) {
    may_be_gone_.push_back(id);
    return;
  }
  object_failure_ = absl::StatusBuilder(std::move(failed)) << "inode " << id;
}

}  // namespace dcfs
