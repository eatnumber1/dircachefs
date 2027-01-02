// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The requests on an open file's data: READ, LSEEK, WRITE, FALLOCATE,
// COPY_FILE_RANGE, FLUSH, FSYNC and FSYNCDIR.

#include <fcntl.h>
#include <linux/fs.h>  // IWYU pragma: keep
#include <linux/stat.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/types/optional_ref.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/ret_check.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/dir_cache_fs_internal.h"
#include "dcfs/fuse_request.h"
#include "dcfs/held.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/open_files.h"
#include "dcfs/periodic_sync.h"
#include "dcfs/protocol_events.h"
#include "dcfs/removed_files.h"
#include "fusewire/fuse_wire.h"

namespace dcfs {

namespace {

// How a declined READ or WRITE with these flags moves its bytes: as one
// direct transfer when the client's file is O_DIRECT (IoFd then gave an
// O_DIRECT descriptor).
FileIo FileIoOf(int request_flags) {
  return (request_flags & O_DIRECT) != 0 ? FileIo::kDirect : FileIo::kBuffered;
}

// The flags of a declined READ or WRITE that a backing descriptor must
// carry for the backing to treat the request as it would the client's:
// O_DIRECT (its alignment rules and its bypass of the page cache) and
// O_NOATIME (no access time). The sync flags need no descriptor: the kernel
// follows a sync write with a FUSE_FSYNC (fs/fuse/file.c:
// fuse_cache_write_iter's generic_write_sync, Linux v7.3-rc7), which Fsync
// serves. PerOpenFlagsTest (per_open_flags_test.cc) pins all three against
// the backing.
// Pinned: FuseRequestFactsTest.ASyncWriteIsFollowedByAnFsyncBeforeItReturns, FuseRequestFactsTest.AReadOrWriteCarriesTheFlagsTheFileHasThen
constexpr int kOwnFdFlags = O_DIRECT | O_NOATIME;

// Phase 1 of a change of a file's data. That of a removed file, which has no
// row (see Setattr), only moves the guards.
absl::StatusOr<Mutation> BeginDataChange(Context &ctx, InodeId id, bool removed,
                                         const SideEffectXattrs &xattrs) {
  if (!removed) return BeginAttrChange(ctx, id, xattrs);
  InodeId ids[] = {id};
  return BeginGuardsOnly(ctx, ids);
}

}  // namespace

absl::StatusOr<HeldFd> DirCacheFS::IoFd(Request &request,
                                        const OpenFiles::Found &found,
                                        int request_flags, bool write) {
  if ((request_flags & kOwnFdFlags) == 0) {
    return write ? found.file->WriteFd() : found.file->fd;
  }
  // O_APPEND too, because an F_SETFL may turn it off while O_DIRECT stays:
  // a descriptor kept with it would append a write the kernel placed.
  int own = request_flags & (O_ACCMODE | O_APPEND | kOwnFdFlags);
  HeldFd fd = open_files_.OwnFdOf(found.handle, own);
  if (fd == nullptr) {
    BackingCall(request, "ReopenFd");
    ASSIGN_OR_RETURN(
        FileDescriptor opened,
        ReopenFd(found.file->fd, own | O_CLOEXEC | O_NOCTTY | O_NONBLOCK));
    fd = HeldFd(std::move(opened));
    open_files_.KeepOwnFd(found.handle, own, fd);
  }
  return fd;
}

absl::Status DirCacheFS::Read(Request &state, FuseRequest &req, InodeId /*ino*/,
                              const ReadRequest &request) {
  ASSIGN_OR_RETURN(OpenFiles::Found found, open_files_.Find(request.fh));
  if (found.file->backing_id.has_value()) {
    // A read, a splice and a mapping of a passthrough file go to the backing
    // file (fs/fuse/file.c:fuse_file_read_iter, fuse_splice_read,
    // fuse_file_mmap, Linux v7.3), so no program waits for this READ: it is a
    // hint, a posix_fadvise(POSIX_FADV_WILLNEED) or a readahead(2)
    // (mm/fadvise.c:generic_fadvise), for pages of the mount's own page cache
    // that nothing will read. The backing gets the hint instead. The answer is
    // an error, which leaves those pages not up to date and which no program is
    // told (fuse_readpages_end); a short one would tell the kernel that the
    // file ends there (fuse_short_read).
    // Pinned: PassthroughRightsFactsTest.OnlyAHintReadsAPassthroughFile
    BackingCall(state, "ReadAhead");
    RETURN_IF_ERROR(ReadAhead(found.file->fd, request.size,
                              static_cast<off_t>(request.offset)));
    return req.ReplyErrno(EIO);
  }
  // The declined path: Open() did not get passthrough for this inode.
  int open_flags = static_cast<int>(request.flags);
  ASSIGN_OR_RETURN(HeldFd fd, IoFd(state, found, open_flags, /*write=*/false));
  BackingCall(state, "ReadFile");
  ASSIGN_OR_RETURN(std::string buf, ReadFile(fd, request.size,
                                             static_cast<off_t>(request.offset),
                                             FileIoOf(open_flags)));
  return req.ReplyBuf(buf);
}

absl::Status DirCacheFS::Write(Request &state, FuseRequest &req,
                               InodeId /*ino*/, const WriteRequest &request) {
  // The declined path: with passthrough granted, the kernel writes through
  // its own backing file and WRITE is never sent for this inode; only
  // reached when Open() did not get passthrough for it.
  ASSIGN_OR_RETURN(OpenFiles::Found found, open_files_.Find(request.fh));
  InodeId id = found.open.ino;
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));

  // Phase 1: the size/mtime/ctime (and side-effect xattrs) this write is
  // about to change. (A writable open already made `id` durably dirty, so
  // this commits without a WAL fsync unless a sync point has cleared that
  // meanwhile.) Phase 3 of the xattrs is the last writable Release().
  ASSIGN_OR_RETURN(
      Mutation mutation,
      BeginDataChange(
          ctx_, id, removed_.Contains(id),
          SideEffectXattrs{.changed = kXattrsRemovedByWrite, .removed = {}}));

  // Phase 2: through the write descriptor, which is there while a file without
  // passthrough is open for writing (KeepsWriteFd), or the open's own (IoFd).
  int open_flags = static_cast<int>(request.flags);
  ASSIGN_OR_RETURN(HeldFd fd, IoFd(state, found, open_flags, /*write=*/true));
  BackingCall(state, "WriteFile");
  ASSIGN_OR_RETURN(size_t n, WriteFile(mutation, caller, fd, request.data,
                                       static_cast<off_t>(request.offset),
                                       request.cache ? FileIo::kWriteback
                                                     : FileIoOf(open_flags)));

  // Phase 3: nothing here -- the attributes stay unknown until the last
  // FORGET records them (ReconcileWritten), not every individual write.
  return req.ReplyWrite(n);
}

absl::Status DirCacheFS::Flush(Request &state, FuseRequest &req,
                               InodeId /*ino*/, const FlushRequest &request) {
  ASSIGN_OR_RETURN(OpenFiles::Found found, open_files_.Find(request.fh));
  // Nothing is recorded here: the file is held until its last RELEASE, so
  // its attributes stay unknown (unknown on read; and while the kernel may
  // store to it unseen, MayStoreUnseen, until the last FORGET), every
  // attribute read meanwhile reads a descriptor dcfs holds (FreshAttr), and
  // the last release records them (FillReleasedAttrs). A record here would
  // store values marked unknown, read by nothing.
  if (CloseCanFail(found.open.writable)) {
    // The inode's one descriptor tells each close what a close of the open's
    // own would (kernel_facts_nfs_test, EachCloseOfTwoOpensTellsTheError). The
    // kernel lets no signal end its wait for this reply (fs/fuse/file.c:
    // fuse_flush, `force`), and dcfs serves nobody else until the server
    // answers.
    // Pinned: PassthroughRightsFactsTest.NoSignalEndsAFlushWait
    BackingCall(state, "FlushFd");
    RETURN_IF_ERROR(FlushFd(found.file->WriteFd()));
    // What a sync point was told first, the server's close no longer tells.
    // Natively every close is told until an fsync has been, and marks nobody as
    // told (fs/nfs/nfs4file.c:nfs4_file_flush, Linux v6.18).
    // Pinned: NfsFactsTest.EachCloseOfTwoOpensTellsTheError
    if (int untold = UntoldWriteError(ctx_, found.open.ino); untold != 0) {
      return ErrnoToStatus(untold,
                           "an earlier write of the file's data failed");
    }
  }
  return req.ReplyErrno(0);
}

absl::Status DirCacheFS::SyncOpenFile(Request &request,
                                      const OpenFiles::Found &found,
                                      bool datasync) {
  InodeId id = found.open.ino;
  // As it is before the wait, for an open that is gone after it: its error is
  // told all the same, and the last close of the file forgets what it was
  // (EndWriteErrors).
  const uint64_t *seen_before = open_files_.WriteErrorsSeenOf(found.handle);
  uint64_t seen = seen_before == nullptr ? 0 : *seen_before;
  int owed = OwedWriteError(ctx_, id, seen);
  BackingCall(request, "FsyncFd");
  absl::Status synced = FsyncFd(found.file->fd, datasync);
  if (!synced.ok() && removed_.Contains(id)) {
    // (No row to mark, nor to make: nothing would clear it.)
    NoteWriteError(ctx_, id, StatusToErrno(synced));
  } else if (!synced.ok()) {
    // The kernel says it once: dcfs's own fsync of the file would return 0
    // (DirtyNeeds::kFailed). Without the mark a power loss could leave the
    // cache a size the disk does not have, no more.
    absl::Status marked = MarkSyncFailed(ctx_, id, StatusToErrno(synced));
    LOG_IF(WARNING, !marked.ok())
        << "marking inode " << id << ", whose fsync failed: " << marked;
  }
  // To each open its own: the descriptor that was told is that of all of them,
  // or a sync point's.
  uint64_t *seen_now = open_files_.WriteErrorsSeenOf(found.handle);
  int told = TellWriteError(ctx_, id, seen_now == nullptr ? seen : *seen_now);
  if (told == 0 && seen_now == nullptr) told = owed;
  RETURN_IF_ERROR(synced);
  if (told != 0) {
    return ErrnoToStatus(told, "an earlier write of the file's data failed");
  }
  return absl::OkStatus();
}

absl::Status DirCacheFS::SyncIfAsked(Request &request,
                                     const OpenFiles::Found &found,
                                     int sync_flags) {
  // (O_SYNC has the bit of O_DSYNC, which alone asks for the data.)
  if (sync_flags == 0) return absl::OkStatus();
  return SyncOpenFile(request, found, /*datasync=*/sync_flags == O_DSYNC);
}

absl::Status DirCacheFS::Fsync(Request &state, FuseRequest &req,
                               InodeId /*ino*/, const FsyncRequest &request) {
  ASSIGN_OR_RETURN(OpenFiles::Found found, open_files_.Find(request.fh));
  // A writable open's attributes are not recorded, as in Flush().
  // Backing durability is the backing filesystem's own job; passing the
  // sync through is still correct (and cheap) regardless of `writable`.
  RETURN_IF_ERROR(SyncOpenFile(state, found, request.datasync));
  // The fsync makes durable what the backing filesystem's fsync does, no
  // more (a sync point that runs no syncfs, so the dirty set stays; step
  // 25.28b).
  // What dcfs cached about the file (its inode number, the handle an NFS
  // client holds) is made durable with it.
  RETURN_IF_ERROR(MakeCacheDurable(ctx_));
  return req.ReplyErrno(0);
}

absl::Status DirCacheFS::Fsyncdir(Request &state, FuseRequest &req, InodeId id,
                                  const FsyncdirRequest &request) {
  if (IsStub(id)) return RefuseStub(req, id, "fsyncdir");
  if (auto it = removed_.Find(id); it != removed_.end()) {
    // A removed directory (step 23.2): through its record's descriptor.
    BackingCall(state, "FsyncDirFd");
    RETURN_IF_ERROR(FsyncDirFd(*it->second.fd, request.datasync));
    RETURN_IF_ERROR(MakeCacheDurable(ctx_));
    return req.ReplyErrno(0);
  }
  // Missing row -> ESTALE; see RequireAttr(). There is no phase 1/3 here:
  // the syscall, then the cache's durable point, as in Fsync().
  RETURN_IF_ERROR(RequireAttr(id).status());
  absl::Status synced = FsyncDir(ctx_, state, id, request.datasync);
  // As in Fsync(): a new descriptor each time is told of a write that failed
  // only if nobody was.
  if (!synced.ok() && FsyncTellsOnce(ctx_, S_IFDIR)) {
    absl::Status marked = MarkSyncFailed(ctx_, id, StatusToErrno(synced));
    LOG_IF(WARNING, !marked.ok())
        << "marking directory " << id << ", whose fsync failed: " << marked;
  }
  if (OpenDirectory *open = open_files_.DirectoryOf(request.fh);
      open != nullptr) {
    int told = TellWriteError(ctx_, id, open->write_errors_seen);
    if (synced.ok() && told != 0) {
      synced = ErrnoToStatus(told, "an earlier write of the directory failed");
    }
  }
  RETURN_IF_ERROR(synced);
  RETURN_IF_ERROR(MakeCacheDurable(ctx_));
  return req.ReplyErrno(0);
}

absl::Status DirCacheFS::Fallocate(Request &state, FuseRequest &req, InodeId id,
                                   const FallocateRequest &request) {
  ASSIGN_OR_RETURN(OpenFiles::Found found, open_files_.Find(request.fh));
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
  // With O_APPEND: a file made append-only since the program opened it takes
  // no other open, and an fallocate through the program's own would be served
  // (fs/open.c:vfs_fallocate looks at no O_APPEND, Linux v7.3-rc7).
  // Pinned: WritableOpenFactsTest.AnOpenKeepsItsRightsWhenTheFlagsChange
  HeldFd fd;
  if (KeepsWriteFd(*found.file)) {
    fd = found.file->WriteFd();
  } else {
    ASSIGN_OR_RETURN(FileDescriptor for_this_call,
                     OpenToWrite(state, *found.file, O_WRONLY | O_APPEND));
    fd = HeldFd(std::move(for_this_call));
  }

  // Phase 1.
  const bool removed = removed_.Contains(id);
  // The side-effect xattrs phase 1 forgot, which phase 3 reads back.
  std::vector<std::string_view> read_back;
  ASSIGN_OR_RETURN(
      Mutation mutation,
      BeginDataChange(ctx_, id, removed,
                      SideEffectXattrs{.changed = {},
                                       .removed = kXattrsRemovedByWrite,
                                       .forgotten = &read_back}));

  // Phase 2.
  BackingCall(state, "FallocateFd");
  absl::Status status = FallocateFd(
      mutation, caller, fd, static_cast<int>(request.mode),
      static_cast<off_t>(request.offset), static_cast<off_t>(request.length));
  if (!status.ok()) {
    // A failure's refresh runs as an ordinary fill, after End() (hence
    // status is carried across it). The kernel holds no attributes that could
    // be stale: the file is open for writing (KernelMayWrite).
    if (!removed) {
      mutation.End();
      NoteBestEffort("refresh after a failed fallocate",
                     RefreshAttrsFromFd(ctx_, state, id, fd));
    }
    return absl::StatusBuilder(std::move(status));
  }

  // Phase 3, at most one transaction (row F1513; AttrChangePhase3): the
  // attributes and the xattrs phase 1 forgot, read through `fd`; none while
  // the file is open for writing and phase 1 forgot none. Failures are
  // logged, never replied (audit-races F7).
  if (!removed) {
    AttrChangePhase3(state, mutation, id, fd, read_back, "Fallocate");
  }
  // Before the reply: from then on only the program's own open may keep a
  // program from starting (KeepsWriteFd).
  fd = HeldFd();
  RETURN_IF_ERROR(SyncIfAsked(state, found, found.open.sync_flags));
  return req.ReplyErrno(0);
}

absl::Status DirCacheFS::Lseek(Request &state, FuseRequest &req, InodeId ino,
                               const LseekRequest &request) {
  off_t offset = request.offset;
  int whence = static_cast<int>(request.whence);
  // An open file's request: its handle's inode has the shared backing fd,
  // which also serves a file removed while open (Release closes it, not
  // Unlink). It is not a mutation: no phase, no refresh; lseek changes
  // nothing the cache holds.
  ASSIGN_OR_RETURN(OpenFiles::Found found, open_files_.Find(request.fh));
  RET_CHECK_EQ(found.open.ino, ino)
      << "Lseek on handle " << request.fh << " of another inode";
  const BackingFile &backing_file = *found.file;
  if ((whence == SEEK_DATA || whence == SEEK_HOLE) &&
      !backing_file.backing_id.has_value() && backing_file.writable_refs > 0) {
    // No passthrough and a writer: its stores through a shared mapping sit
    // in the kernel's page cache and reach the backing at writeback or at
    // the unmap (fs/fuse/file.c: fuse_vma_close), so the backing's holes may
    // hold data the file has, and a copy by data ranges would lose it. Answer
    // as the kernel does for a daemon with no lseek operation (fuse_lseek's
    // fallback to generic_file_llseek; that fallback is read, not pinned):
    // the file is all data, to its size.
    // Pinned: FuseRequestFactsTest.AStoresOfASharedMappingReachTheServerAtTheUnmap
    if (offset < 0) {
      // Refused or taken as 0, as the backing has it. Asked for a hole,
      // whatever the program asks for: a filesystem that takes it as 0 may
      // still find no data there.
      // Pinned: LseekFactsTest.ANegativeOffsetIsRefusedOrIsTheStart
      BackingCall(state, "LseekFd");
      RETURN_IF_ERROR(LseekFd(backing_file.fd, offset, SEEK_HOLE).status());
      offset = 0;
    }
    BackingCall(state, "StatFd");
    ASSIGN_OR_RETURN(struct statx stx, StatFd(ctx_, state, backing_file.fd));
    off_t size = static_cast<off_t>(stx.stx_size);
    if (offset >= size) return ErrnoToStatus(ENXIO, "lseek");
    return req.ReplyLseek(whence == SEEK_DATA ? offset : size);
  }
  BackingCall(state, "LseekFd");
  ASSIGN_OR_RETURN(off_t result, LseekFd(backing_file.fd, offset, whence));
  return req.ReplyLseek(result);
}

namespace {

// How much of a copy is made between two looks for a signal: less than a tenth
// of a second of a disk's time, and the calls cost nothing beside it.
constexpr size_t kCopyPiece = size_t{8} << 20;

}  // namespace

absl::StatusOr<size_t> DirCacheFS::CopyPieces(
    Request &state, const Mutation &mutation, const Credentials &caller,
    const FileDescriptor &from, const FileDescriptor &to,
    const CopyFileRangeRequest &request) const {
  size_t most =
      ctx_.filesystem.copy_ends_at_a_signal ? kCopyPiece : request.length;
  size_t copied = 0;
  while (true) {
    size_t piece = std::min<size_t>(most, request.length - copied);
    BackingCall(state, "CopyFileRangeFd");
    absl::StatusOr<size_t> more = CopyFileRangeFd(
        mutation, caller, from, request.off_in + static_cast<off_t>(copied), to,
        request.off_out + static_cast<off_t>(copied), piece,
        static_cast<unsigned int>(request.flags));
    if (!more.ok()) {
      if (copied != 0) return copied;
      return more;
    }
    copied += *more;
    if (*more < piece || copied == request.length ||
        state.interrupts->Interrupted()) {
      return copied;
    }
  }
}

absl::Status DirCacheFS::CopyFileRange(Request &state, FuseRequest &req,
                                       InodeId /*ino_in*/,
                                       const CopyFileRangeRequest &request) {
  ASSIGN_OR_RETURN(OpenFiles::Found from, open_files_.Find(request.fh_in));
  ASSIGN_OR_RETURN(OpenFiles::Found to, open_files_.Find(request.fh_out));
  const InodeId out = to.open.ino;
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
  HeldFd out_fd = to.file->WriteFd();
  // No copy may go to a descriptor with O_APPEND. The program's own has it no
  // more: the kernel would have refused the copy itself, before any request
  // (fs/read_write.c:generic_copy_file_checks, Linux v7.3-rc7). It was opened
  // with it, and fcntl(2) cleared it since, of which no request tells.
  // Pinned: WritableOpenFactsTest.ACopyIsRefusedOnlyWhileTheDestinationAppends
  if (!KeepsWriteFd(*to.file) || to.file->write_fd_appends) {
    absl::StatusOr<FileDescriptor> opened =
        OpenToWrite(state, *to.file, O_WRONLY);
    // A file made append-only since the program opened it takes no such open,
    // but a copy through the program's own: the kernel makes that one itself,
    // through its own open file (fs/fuse/file.c:fuse_copy_file_range, Linux
    // v7.3-rc7). An immutable one takes neither open, nor a copy.
    // Pinned: WritableOpenFactsTest.AnOpenKeepsItsRightsWhenTheFlagsChange
    // Pinned: KernelFactsFuseRequestsTest.ADeclinedCopyIsTheKernels
    if (StatusToErrno(opened.status()) == EPERM &&
        OpenToWrite(state, *to.file, O_WRONLY | O_APPEND).ok()) {
      return ErrnoToStatus(EOPNOTSUPP,
                           "a copy to a file made append-only since its open");
    }
    RETURN_IF_ERROR(opened.status());
    out_fd = HeldFd(*std::move(opened));
  }

  // Phase 1, as a declined Write: the destination's attributes and the
  // xattrs a write removes. The destination is open for writing, so its
  // attributes stay unknown until its last release anyway.
  const bool removed = removed_.Contains(out);
  // The side-effect xattrs phase 1 forgot, which phase 3 reads back.
  std::vector<std::string_view> read_back;
  ASSIGN_OR_RETURN(
      Mutation mutation,
      BeginDataChange(ctx_, out, removed,
                      SideEffectXattrs{.changed = {},
                                       .removed = kXattrsRemovedByWrite,
                                       .forgotten = &read_back}));
  // Phase 2. Whatever the backing filesystem says is replied (EINVAL for
  // overlapping ranges of one file, ...); the kernel falls back to copying the
  // data itself for EOPNOTSUPP and EXDEV.
  absl::StatusOr<size_t> copied =
      CopyPieces(state, mutation, caller, from.file->fd, out_fd, request);
  if (!copied.ok()) {
    if (!removed) {
      mutation.End();
      NoteBestEffort("refresh after a failed copy_file_range",
                     RefreshAttrsFromFd(ctx_, state, out, out_fd));
    }
    return copied.status();
  }
  // Phase 3, at most one transaction (row F1513; AttrChangePhase3): the
  // destination's attributes (kept unknown while it is open for writing)
  // and the xattrs phase 1 forgot, read through `out_fd`; none while it is
  // open for writing and phase 1 forgot none. Failures are logged, never
  // replied.
  if (!removed) {
    AttrChangePhase3(state, mutation, out, out_fd, read_back, "CopyFileRange");
  }
  out_fd = HeldFd();  // before the reply, as Fallocate's
  // At the source's end there was nothing to copy, and nothing is synced
  // (fs/read_write.c:vfs_copy_file_range, Linux v6.12, v6.18): a disk may
  // sleep.
  // Pinned: CopyFactsTest.ACopyFromTheSourcesEndCopiesNothing
  if (*copied == 0) return req.ReplyWrite(0);
  // (For the source's flags too, as xfs and btrfs sync a clone:
  // fs/xfs/xfs_file.c:xfs_file_remap_range.) Read, not pinned: a kernel
  // whose clones were not synced would only cost a sync that is not needed.
  RETURN_IF_ERROR(
      SyncIfAsked(state, to, from.open.sync_flags | to.open.sync_flags));
  return req.ReplyWrite(*copied);
}

}  // namespace dcfs
