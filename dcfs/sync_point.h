// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_SYNC_POINT_H_
#define DCFS_SYNC_POINT_H_

#include <cstdint>
#include <optional>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "dcfs/context.h"
#include "dcfs/disk_wait.h"
#include "dcfs/metadata_cache.h"

namespace dcfs {

// One sync point of the backing filesystem, done an object at a time (docs/
// plan/notes/sync-timer-design-2026-12-23.md; formal/writeback.tla): the
// session loop calls Step between two requests, and the point keeps no more of
// an object across steps than its number. By default an fsync of each object,
// the directories first: fsync(2) makes no name durable, so an object is synced
// only once the directory that holds its name has been. A row goes only once
// its fsync has returned 0, and on NFS a file's only after kSyncfs too. Or, of
// a filesystem that has one commit for all, one commit
// (SyncScheme::kOneCommit).
class SyncPoint {
 public:
  // Of the rows that are `old` enough. `beside_unproved`: an earlier point
  // waits for its proof (AwaitsProof), whose rows need no other commit. Each
  // Step is given it.
  explicit SyncPoint(const DirtyBounds &old, bool beside_unproved = false)
      : old_(old), beside_unproved_(beside_unproved) {}

  // Does the next piece of the point: whether there was one. An object whose
  // open or fsync fails keeps its row, and the point goes on past it
  // (object_failure); a written file's is marked (MarkSyncFailed). Fails if the
  // backing filesystem has stopped (CheckStillRunning) or the cache's database
  // does; the caller then ends the point. `unproved` is the earlier point that
  // waits, if there is one.
  absl::StatusOr<bool> Step(Context &ctx, Request &request,
                            const SyncPoint *absl_nullable unproved = nullptr)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Whether it has done all it can until a change of dcfs's own proves that
  // its commit succeeded (SyncScheme::kOneCommitProvedLater); whether one has.
  // It then goes on, with Step.
  bool AwaitsProof() const { return part_ == Part::kProof; }
  // Whether something has changed since its walk began.
  bool SomethingChanged(const Context &ctx) const {
    return ctx.dirty.changes != changes_;
  }
  // The rows it was to sync: none of them that is left drives another point
  // (docs/rules/style/no-retry-loops.md) until something has changed.
  const DirtyBounds &Tried() const { return old_; }
  // Whether rows wait for a proof, this one's or an earlier one's.
  bool SomeWait() const { return AwaitsProof() || beside_unproved_; }
  bool Proved(const Context &ctx) const {
    return ctx.dirty.proved_at > ProvedPast();
  }
  uint64_t ProvedPast() const { return committed_at_.seq; }
  // The oldest rows a point of one commit has left that a later one may sync,
  // those made or changed since it began among them.
  absl::StatusOr<OldestDirty> Left(Context &ctx) const;

  // How many rows went, and the last object's failure, if any.
  int64_t cleared() const { return cleared_; }
  const absl::Status &object_failure() const { return object_failure_; }
  // The objects it could not open that may be gone (MayBeGone): no failure of
  // the point, and their rows stay.
  const std::vector<InodeId> &may_be_gone() const { return may_be_gone_; }

 private:
  // The parts of a point, most of them a walk of the dirty table.
  enum class Part {
    kStart,
    // An fsync of each object: the directories changed since their create; the
    // new objects those cover (BackingFilesystem::name_brings_object), and the
    // new directories none does; the rest.
    kChangedDirectories,
    kNewObjects,
    kOthers,
    // On NFS (BackingFilesystem::syncfs_leaves_commits), if a file was fsynced:
    // one syncfs, as the client tells an fsync nothing of a COMMIT that failed
    // once it has let go of the file (formal/nfs_sync.tla, Point); and those
    // files' rows.
    kSyncfs,
    kFsyncedFiles,
    // One commit: written files' data; the commit; the files' fsyncs; whether
    // it all succeeded (asked, or waited for); the rows that nothing has
    // changed since the commit.
    kWriteOut,
    kCommit,
    kWrittenFiles,
    kVerdict,
    kProof,
    kCommitted,
    kEnd,
  };
  enum class Looked { kNothingLeft, kPassedOne, kSynced };

  // Whether there is more after this step's share.
  absl::StatusOr<bool> LookOn(Context &ctx, Request &request,
                              const SyncPoint *absl_nullable unproved)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // Does the next piece of the part it is in, a walk's next `most` rows, or
  // goes on to the next part.
  absl::StatusOr<Looked> Look(Context &ctx, Request &request,
                              const SyncPoint *absl_nullable unproved, int most)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // What a part's walk does with a row: kPassedOne or kSynced.
  using LookAtRow = DiskRef<absl::StatusOr<Looked>(const DirtyRow &)>;
  // Looks at the rows of `kind` in the next stretch, of `most` rows, up to one
  // it syncs; kNothingLeft at the table's end.
  absl::StatusOr<Looked> Walk(Context &ctx, int most, DirtyKind kind,
                              LookAtRow look)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::StatusOr<Looked> LookAtDirectory(Context &ctx, Request &request,
                                         const DirtyRow &row)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::StatusOr<Looked> LookAtOther(Context &ctx, Request &request,
                                     const DirtyRow &row)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::StatusOr<Looked> LookAtFsynced(Context &ctx, Request &request,
                                       const DirtyRow &row);
  // One commit's.
  absl::StatusOr<Looked> LookAtCommitted(Context &ctx, Request &request,
                                         const DirtyRow &row);
  // Whether a regular file of `row` needs its own fsync, and the commit does
  // not do.
  bool NeedsOwnFsync(const DirtyRow &row) const;
  void NoteLeft(const DirtyRow &row);
  absl::StatusOr<Looked> WriteOut(Context &ctx, Request &request,
                                  const SyncPoint *absl_nullable unproved,
                                  const DirtyRow &row)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::StatusOr<bool> WriteData(Context &ctx, Request &request,
                                 const DirtyRow &row)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::StatusOr<Looked> SyncWritten(Context &ctx, Request &request,
                                     const DirtyRow &row)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // Begins the part `next`: kNothingLeft if it is the end.
  Looked GoTo(Part next);
  // kStart: the scheme's first walk. kCommit.
  Part Begin(Context &ctx);
  absl::StatusOr<Looked> Commit(Context &ctx, Request &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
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
                                                   Request &request,
                                                   const DirtyRow &directory)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::StatusOr<InodeId> Above(Context &ctx, Request &request,
                                InodeId directory)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // Whether the commit covered `row`, nothing having changed it since, nor
  // since a file's own call that came before the commit.
  bool Committed(const Context &ctx, const DirtyRow &row) const;
  // Whether every name that `id` has in directories whose oldest row is of
  // `dirty_since` (0: none has one) is durable.
  bool NameDurable(const Context &ctx, InodeId id, uint64_t dirty_since) const;
  absl::StatusOr<bool> FileNameDurable(Context &ctx, InodeId id) const;

  // Runs `sync`, dcfs's call that may tell that `object`'s data was not
  // written, on it: whether it succeeded. An error keeps the row, a written
  // file's marked.
  absl::StatusOr<bool> Try(Context &ctx, Request &request,
                           const DirtyRow &object,
                           DiskRef<absl::Status(const FileDescriptor &)> sync)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // One object's part: whether its row went. A file's on NFS does not yet.
  absl::StatusOr<bool> Sync(Context &ctx, Request &request,
                            const DirtyRow &object)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::StatusOr<bool> FsyncAndClear(Context &ctx, Request &request,
                                     const DirtyRow &object)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The point goes on past what failed for one object.
  void NoteFailure(InodeId id, absl::Status failed);
  // Clears the rows of the new objects of a stretch that their directories'
  // fsyncs have covered.
  absl::Status ClearNewObjects(Context &ctx, const DirtyStretch &stretch);
  // Clears the rows of `covered_`.
  absl::Status ClearCoveredObjects(Context &ctx);

  DirtyBounds old_;
  Part part_ = Part::kStart;
  // The last row of the walk looked at.
  InodeId after_ = 0;
  // As the point began, or its commit (kCommit). A directory whose row is
  // younger had none then, or has been synced since: the names it had are
  // durable, whatever has come into it after them. Nothing else is remembered
  // of the directories synced.
  ObjectSnapshot began_ = {};
  // The directories synced, or tried in vain: none is tried again, for itself
  // or for an object below it. And the written files whose row does not go
  // with the commit.
  absl::flat_hash_set<InodeId> tried_;
  // The files fsynced whose rows wait for the syncfs.
  absl::flat_hash_set<InodeId> fsynced_;
  // Whether an earlier point waits for its proof, whose rows no commit of this
  // one has covered.
  bool beside_unproved_;
  // The guards' clock when the commit returned.
  CacheFill committed_at_ = {};
  // As the walk began, and the oldest rows it met that it has to leave to a
  // later point, too young or tried in vain: written files', which the commit
  // does not cover, and others.
  ObjectSnapshot walked_from_ = {};
  OldestDirty left_written_ = {};
  OldestDirty left_others_ = {};
  // DirtyState::changes as the walk began.
  uint64_t changes_ = 0;
  // Whether files' times may be in memory alone (LookForHeldTimes).
  bool times_held_back_ = false;
  // Whether a row that can be synced was seen, a new object, and a directory
  // whose old change is not durable.
  bool due_ = false;
  bool new_objects_ = false;
  bool directory_left_ = false;
  // This step's: the objects found durable, and whether it had to ask the
  // backing filesystem for a name.
  std::vector<InodeId> covered_;
  bool asked_backing_ = false;
  int64_t cleared_ = 0;
  absl::Status object_failure_ = absl::OkStatus();
  std::vector<InodeId> may_be_gone_;
};

}  // namespace dcfs

#endif  // DCFS_SYNC_POINT_H_
