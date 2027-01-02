// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A file's opens, from the first to what the last leaves: OPEN, CREATE,
// TMPFILE, RELEASE and FORGET.

#include <fcntl.h>
#include <linux/fs.h>  // FS_IOC_*, RENAME_*
#include <linux/stat.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "absl/base/thread_annotations.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "bedrock/credentials.h"
#include "bedrock/escape.h"
#include "bedrock/fd.h"
#include "bedrock/ret_check.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/dir_cache_fs_internal.h"
#include "dcfs/disk_wait.h"
#include "dcfs/file_holds.h"
#include "dcfs/fuse_request.h"
#include "dcfs/held.h"
#include "dcfs/hidden_files.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/open_files.h"
#include "dcfs/protocol_events.h"
#include "dcfs/removed_files.h"
#include "fusewire/fuse_wire.h"

namespace dcfs {

bool DirCacheFS::HasNoName(InodeId id) const {
  if (!ctx_.hidden_files.has_value()) return false;
  absl::StatusOr<CachedAttr> row = GetAttr(ctx_, id);
  return row.ok() && row->st.st_nlink == 0;
}

bool DirCacheFS::ReleasedXattrsWanted(InodeId id) const {
  return IsWrittenFile(id) && !removed_.Contains(id);
}

void DirCacheFS::RecordReleasedXattrs(Request &request, InodeId id,
                                      const FileDescriptor &fd) {
  if (!ReleasedXattrsWanted(id)) return;
  CacheFill snapshot = BeginFill(ctx_);
  std::optional<std::vector<std::pair<std::string, std::string>>> xattrs =
      ReadReleasedXattrs(ctx_, request, id, fd);
  if (!xattrs.has_value()) return;
  absl::Status recorded = FillXattrs(ctx_, snapshot, id, *xattrs).status();
  if (!recorded.ok()) {
    LOG(WARNING) << "Release: could not record the xattrs of written inode "
                 << id << ", leaving them as they are: " << recorded;
  }
}

absl::Status DirCacheFS::BeginWriting(const AnswerMark &mark, InodeId id) {
  holds_.BeginWriting(mark, id);
  // A removed object has no row to mark (see Setattr); being in
  // holds_ still gives its attribute replies a zero timeout. But one that a
  // resolve gave its row back, which the settle could not read
  // (SettleReinstated), is marked: a sync point may have cleared the row that
  // ReinstateInode marked, and what is stored from here on is owed.
  bool removed = removed_.Contains(id);
  if (removed && !removed_.identities().Reinstated(id)) return absl::OkStatus();
  // Ends right away: for as long as the open lasts, holds_ (not an
  // in-flight mutation) is what keeps the attributes unknown (see
  // RefreshAttrs), and the kernel itself removes
  // security.capability through the mount before any write. The copy a
  // read-only open's hold keeps goes in the same phase 1 (FOpenW).
  absl::Status begun =
      BeginWrites(
          ctx_, id,
          SideEffectXattrs{.changed = kXattrsRemovedByWrite, .removed = {}})
          .status();
  if (removed) return absl::IsNotFound(begun) ? absl::OkStatus() : begun;
  RETURN_IF_ERROR(begun);
  // Its last FORGET looks at it again (see ReconcileWritten); the held
  // descriptor comes at its last close. Only once its phase 1 wrote the
  // written hold: a failed one leaves the open failed and nothing to hold
  // (written_ is what wants the row: FileHolds::Reconcile).
  written_.Add(mark, id);
  return absl::OkStatus();
}

void DirCacheFS::EndFailedWriter(const AnswerMark &mark, InodeId id,
                                 BackingFile &file) {
  EndWriting(mark, id, /*stored=*/true);
  file.DropWriterState();
}

namespace {

// Takes `n` of the kernel's lookups of `id` off `lookups`; returns whether
// that was its last one. Of the table's effects only these two are the
// counts': its Noted and ForgetWarnings are Forget's and ForgetMulti's own
// (NoteLifetime, bad_time_warned_) until they run on the table (row F2004,
// slice 1.3b), and with no written file or record in it (dir_cache_fs.h,
// lookups_) it gives no DropRecord or Reconcile.
bool DropLookups(DaemonLifetimes &lookups, InodeId id, uint64_t n) {
  bool last = false;
  for (const DaemonLifetimes::Effect &effect : StepLifetime(
           lookups, DaemonLifetimes::Forgot{.forget = {.id = id, .n = n}})) {
    if (const auto *undercount =
            std::get_if<DaemonLifetimes::LogUndercount>(&effect)) {
      // dcfs counted fewer lookups than the kernel holds: some reply that
      // handed out `id` was not counted. A removed record for it may then
      // go too early (its last references get ESTALE), never too late.
      LOG(ERROR) << "FORGET of " << undercount->n << " lookups of nodeid "
                 << undercount->id << ", but only " << undercount->counted
                 << " counted";
    } else if (std::holds_alternative<DaemonLifetimes::LastLookupGone>(
                   effect)) {
      last = true;
    }
  }
  return last;
}

}  // namespace

void DirCacheFS::Forget(Request &request, FuseRequest &req, InodeId id,
                        uint64_t nlookup) {
  // The last FORGET of a removed object closes its descriptor, which lets
  // the backing filesystem free it; that of a file written during this run
  // reconciles its attributes (see ReconcileWritten).
  // See design.md "mmap after close" (held-fd workaround).
  if (DropLookups(lookups_, id, nlookup)) {
    ForgetRemovedFile(request, id);
    placeholders_.erase(id);
    walks_.Forgot(static_cast<Ino>(id));
    const InodeId ids[] = {id};
    ReconcileWritten(request, ids);
    bad_time_warned_.erase(id);
    DropHeldGeneration(id);
    ctx_.keeps_atime.erase(id);
    ctx_.interrupted_readings.Drop(id);
    ctx_.owner_is_mapped.erase(id);
    spinups_.Forgot(static_cast<Ino>(id));
  }
  NoteLifetime(id, LifetimeStep::kForgot, nlookup);
  // forget/forget_multi have no error reply: fuse_reply_none is the only
  // valid one.
  req.ReplyNone();
}

void DirCacheFS::ForgetMulti(Request &request, FuseRequest &req,
                             std::span<const ForgetOne> forgets) {
  // The batch's written files are reconciled together: one transaction
  // (see ReconcileWritten).
  std::vector<InodeId> dropped;
  for (const ForgetOne &forget : forgets) {
    InodeId id = static_cast<InodeId>(forget.nodeid);
    if (DropLookups(lookups_, id, forget.nlookup)) {
      ForgetRemovedFile(request, id);
      placeholders_.erase(id);
      walks_.Forgot(static_cast<Ino>(id));
      dropped.push_back(id);
    }
  }
  ReconcileWritten(request, dropped);
  for (InodeId id : dropped) {
    bad_time_warned_.erase(id);
    DropHeldGeneration(id);
    ctx_.keeps_atime.erase(id);
    ctx_.interrupted_readings.Drop(id);
    ctx_.owner_is_mapped.erase(id);
    spinups_.Forgot(static_cast<Ino>(id));
  }
  for (const ForgetOne &forget : forgets) {
    NoteLifetime(static_cast<InodeId>(forget.nodeid),
                 LifetimeStep::kForgotInBatch, forget.nlookup);
  }
  req.ReplyNone();
}

void DirCacheFS::ForgetRemovedFile(Request &request, InodeId id) {
  if (ctx_.hidden_files.has_value()) ctx_.hidden_files->Forgotten(id);
  // A file that a link gave a name again is hidden from nobody by its hidden
  // one.
  std::optional<uint64_t> hidden;
  if (auto it = removed_.Find(id); it != removed_.end() && !it->second.named) {
    hidden = it->second.row.backing_ino;
  }
  ForgetRecord(request, id, ReinstatedHold::kNone);
  if (hidden.has_value()) RemoveHiddenNames(request, *hidden);
}

absl::StatusOr<BackingFile> DirCacheFS::MakeBackingFile(Request &request,
                                                        InodeId id) {
  RETURN_IF_ERROR(registrar_.CheckDevice());
  // A removed object (step 23.2) is reopened through the descriptor its
  // record holds (an open of /proc/<pid>/fd/<n> of an O_PATH descriptor on
  // an unlinked file); anything else as OpenNodeToServe does.
  auto removed = removed_.Find(id);
  auto open_node = [&](int flags) ABSL_EXCLUSIVE_LOCKS_REQUIRED(
                       kMayWaitForDisk) -> absl::StatusOr<FileDescriptor> {
    if (removed != removed_.end()) {
      BackingCall(request, "ReopenFd");
      return ReopenFd(*removed->second.fd, flags);
    }
    return OpenNodeToServe(ctx_, request, id, flags);
  };
  ASSIGN_OR_RETURN(FileDescriptor fd, open_node(O_RDONLY | O_CLOEXEC));

  // Ask the kernel to serve reads and writes itself, through its own
  // backing file on `fd`'s object, opened with each client's flags
  // (fs/fuse/passthrough.c:fuse_passthrough_open, Linux v7.3-rc7): `fd`
  // names the object; no client I/O goes through it. No backing id means
  // the kernel refused (PassthroughRegistrar), not a dcfs-level error:
  // Read()/Write() below serve the data themselves. This is called at most
  // once per inode (see BackingFile's comment): every later Open()/Create()
  // of the same inode reuses the backing_id this call returns.
  // Pinned: PassthroughRightsFactsTest.AClientOpensItsBackingWithItsFlags
  std::optional<BackingId> backing_id = registrar_.Register(fd);

  return BackingFile{.fd = HeldFd(std::move(fd)),
                     .backing_id = std::move(backing_id)};
}

std::optional<int32_t> DirCacheFS::IdOf(const BackingFile &file) {
  if (!file.backing_id.has_value()) return std::nullopt;
  return file.backing_id->value();
}

absl::StatusOr<std::optional<int32_t>> DirCacheFS::CountCreatedOpen(
    Request &request, InodeId id, int flags, bool joins) {
  bool writable = (flags & O_ACCMODE) != O_RDONLY;
  // The create's own open of the file asked the backing whether it may write.
  auto write_descriptor =
      [&](const BackingFile &file) ABSL_EXCLUSIVE_LOCKS_REQUIRED(
          kMayWaitForDisk) -> absl::StatusOr<WriteDescriptor> {
    if (!writable || !KeepsWriteFd(file)) return WriteDescriptor{};
    return ReopenToWrite(request, file, flags);
  };
  Held<BackingFile> file = open_files_.FileOf(id);
  WriteDescriptor brought;
  if (!joins) {
    ASSIGN_OR_RETURN(BackingFile made, MakeBackingFile(request, id));
    ASSIGN_OR_RETURN(brought, write_descriptor(made));
    file = open_files_.Add(id, std::move(made));
    CountOpen(AnswerMark(ctx_.answers, id), id, *file);
  } else {
    // Counted before it waits, as OpenInode's.
    CountOpen(AnswerMark(ctx_.answers, id), id, *file);
    absl::StatusOr<WriteDescriptor> opened = write_descriptor(*file);
    if (!opened.ok()) {
      file.LetGo();
      GiveBackFailedOpen(request, AnswerMark(ctx_.answers, id), id,
                         /*writable=*/false, HoldRow::kNotWritten);
      return opened.status();
    }
    brought = *std::move(opened);
  }
  if (writable) AddWriter(request, id, *file, std::move(brought));
  return IdOf(*file);
}

void DirCacheFS::CountOpen(const AnswerMark &mark, InodeId id,
                           BackingFile &file) {
  bool held_before = !holds_.Hold(mark, id);
  if (file.refs++ == 0) file.held_before = held_before;
  ++file.changes;
}

absl::Status DirCacheFS::HoldCreatedOpen(const AnswerMark &mark, InodeId id,
                                         bool writable, bool joins) {
  // Phase 1 for every write the kernel will make through the passthrough
  // fd, as in Open(), right after the BackingFile is registered.
  if (writable) return BeginWriting(mark, id);
  // A read-only create holds the file as a cold read-only open does
  // (OpenInode: unknown on read), or joins its hold as OpenInode's shared
  // path does (with a writer, FileHolds::Reconcile leaves the row as it is).
  return holds_.HoldForReading(mark, id, joins);
}

void DirCacheFS::GiveBackFailedOpen(Request &request, const AnswerMark &mark,
                                    InodeId id, bool writable, HoldRow row) {
  // `mark` lasts over the close of the shared descriptor: nobody has written
  // through it, so whatever the row says then is right.
  // The entry is there: this open's reference keeps it (only the end of
  // the last counted open erases it).
  Held<BackingFile> file = open_files_.FileOf(id);
  if (writable && --file->writable_refs == 0) {
    EndFailedWriter(mark, id, *file);
  }
  // Others' opens keep their entry, registration, hold and held_inodes row.
  if (--file->refs > 0) return;
  if (file->was_closed) {
    // Another's, whose release left the file to this one.
    RetireClosed(request, id,
                 EndFile(request, mark, id, std::move(file), /*writes=*/false,
                         /*released=*/{}, /*attr=*/std::nullopt));
    return;
  }
  bool held_before = file->held_before;
  // The table's is the last Held of it.
  file.LetGo();
  open_files_.Erase(id);
  // A hold that a failed record kept goes on: only a record ends it.
  if (held_before) return;
  holds_.LetGo(mark, id);
  if (row == HoldRow::kNotWritten) return;
  // The held_inodes row a read-only create's HoldInode wrote goes with the
  // hold; if it cannot, the hold stays (as a failed last release's).
  if (absl::Status ended = holds_.Reconcile(mark, id); !ended.ok()) {
    holds_.Hold(mark, id);
    LOG(WARNING) << "could not end the hold of inode " << id
                 << " after its open failed, left held: " << ended;
  }
}

OpenReply DirCacheFS::OpenReplyOf(absl::optional_ref<const int32_t> backing_id,
                                  bool writable) const {
  // A declined open for writing keeps its FLUSH: the kernel holds pages of the
  // file, which it writes at a close, telling of one that failed, only where it
  // sends one. It tells the first close alone, whoever's it is
  // (mm/filemap.c:filemap_check_errors, Linux v6.18 and v7.3): so a reader's,
  // which natively fails on none of a writer's pages, has no FLUSH.
  // FullBackingTest.AReadersCloseTakesNoWritersError shows it through dcfs.
  // Read, not pinned: filemap_check_errors clears the inode's error at the
  // first close that asks; if it did not, a writer would hear of it all the
  // same, and a reader still has nothing to hear
  return {.backing_id = backing_id.as_optional(),
          .no_flush =
              !writable || (backing_id.has_value() && !CloseCanFail(writable))};
}

absl::Status DirCacheFS::NameRefusingFlag(Request &request,
                                          const FileDescriptor &fd,
                                          const absl::Status &refused) {
  if (StatusToErrno(refused) != EPERM) return refused;
  BackingCall(request, "IoctlFd");
  absl::StatusOr<std::string> got =
      IoctlFd(fd, FS_IOC_GETFLAGS, "", sizeof(int));
  int flags = got.ok() ? InodeFlagsIn(*got) : 0;
  if ((flags & (FS_IMMUTABLE_FL | FS_APPEND_FL)) == 0) return refused;
  return ErrnoToStatus(
      EPERM, absl::StrCat(
                 "Writable open: the backing file is ",
                 (flags & FS_IMMUTABLE_FL) != 0 ? "immutable" : "append-only"));
}

absl::StatusOr<WriteDescriptor> DirCacheFS::ReopenToWrite(
    Request &request, const BackingFile &shared, int flags) {
  if (!ctx_.filesystem.has_inode_flags) {
    // Nothing set since can refuse this open beside the descriptor there is,
    // and its close would wait until the server has the writers' data
    // (fs/nfs/nfs4file.c:nfs4_file_flush, Linux v7.3-rc7): none is made. And
    // never O_APPEND, so that none has to replace it.
    // Pinned: NfsFactsTest.EachCloseOfTwoOpensTellsTheError
    if (shared.write_fd != nullptr) {
      return WriteDescriptor{.fd = shared.write_fd,
                             .appends = shared.write_fd_appends};
    }
    flags &= ~O_APPEND;
  }
  absl::StatusOr<FileDescriptor> opened = OpenToWrite(request, shared, flags);
  if (!opened.ok()) {
    return NameRefusingFlag(request, shared.fd, opened.status());
  }
  if (!KeepsWriteFd(shared)) return WriteDescriptor{};
  return WriteDescriptor{.fd = HeldFd(*std::move(opened)),
                         .appends = (flags & O_APPEND) != 0,
                         .may_write = (flags & O_ACCMODE) != O_ACCMODE};
}

void DirCacheFS::AddWriter(Request &request, InodeId id, BackingFile &file,
                           WriteDescriptor brought) {
  HeldFd goes = file.CountWriter(std::move(brought));
  if (goes == nullptr || !ctx_.filesystem.flushes_at_close) return;
  // What a close of it is told is the writers', at theirs (Flush). Its own is
  // made by the last that uses it: here one of a dup. (If none can be had,
  // nothing says that data was lost, and the writers' closes ask again.)
  absl::StatusOr<FileDescriptor> closes = syscalls::dup(goes);
  if (!closes.ok()) return;
  BackingCall(request, "Close");
  RecordWriteError(id, closes->Close(), /*last=*/false);
}

namespace {

// What an open(2) with `flags` asks of the file. An execve(2)'s says so by a
// flag of the kernel's own (include/linux/fs.h:__FMODE_EXEC), which no open(2)
// can set and the FUSE OPEN carries (nfs_acl_test's `program`): it reads the
// file, and needs only the right to run it.
// Pinned: KernelFactsFuseRequestsTest.OnlyTheOpenOfAnExecSaysThatItIsOne
int AccessModeOf(int flags) {
  constexpr int kForExec = 1 << 5;
  if ((flags & kForExec) != 0) return X_OK;
  switch (flags & O_ACCMODE) {
    case O_RDONLY:
      return R_OK;
    case O_WRONLY:
      return W_OK;
    default:
      return R_OK | W_OK;
  }
}

}  // namespace

absl::Status DirCacheFS::Open(Request &state, FuseRequest &req, InodeId id,
                              const OpenRequest &request) {
  if (IsStub(id)) return RefuseStub(req, id, "open");
  int open_flags = static_cast<int>(request.flags);
  RETURN_IF_ERROR(AskAsCaller(state, req, id, AccessModeOf(open_flags)));
  if (constexpr int kDirectAppend = O_DIRECT | O_APPEND;
      ctx_.filesystem.refuses_direct_append &&
      (open_flags & kDirectAppend) == kDirectAppend) {
    return ErrnoToStatus(EINVAL, "an open with O_DIRECT and O_APPEND");
  }
  // The revalidation model's OpenF (formal/reval.tla): how the open ended,
  // and the shared backing fd it left.
  const bool shared = HasOpenFiles(id);
  std::optional<SharedFd> opened;
  absl::Status status = OpenInode(state, req, id, request, opened);
  ctx_.events->FileOpened(ctx_, id, open_flags, shared, status,
                          opened.has_value() ? *opened : SharedFdOf(id));
  if (status.ok()) {
    NoteLifetime(id, LifetimeStep::kOpened,
                 (open_flags & O_ACCMODE) != O_RDONLY ? 1 : 0);
  }
  return status;
}

void DirCacheFS::CountWriter(Request &request, InodeId id, BackingFile &file,
                             WriteDescriptor brought) {
  bool first = file.writable_refs == 0;
  AddWriter(request, id, file, std::move(brought));
  if (!first) return;
  BackingCall(request, "StatFd");
  absl::StatusOr<struct statx> now = StatFd(ctx_, request, file.fd);
  WarnUncached(ctx_, id, now.status(),
               "could not read the attributes before the first open for "
               "writing, which counts as one that stored");
  file.before_writes = now.ok() ? std::optional(*now) : std::nullopt;
}

absl::Status DirCacheFS::OpenInode(Request &state, FuseRequest &req, InodeId id,
                                   const OpenRequest &request,
                                   std::optional<SharedFd> &opened_file) {
  int open_flags = static_cast<int>(request.flags);
  // RequireAttr(), not GetAttr(): the kernel's generic open path
  // (do_file_open_root, fs/namei.c) automatically retries a failed open
  // once with LOOKUP_REVAL after -ESTALE, and that second FUSE OPEN hits
  // this same call against the now-invalidated row -- which must come
  // back ESTALE again, not ENOENT. A removed object (step 23.2) is
  // answered by its record (reopened through its descriptor below).
  // Pinned: FuseRequestFactsTest.AnOpenAnsweredEstaleRetriesOnceWithReval
  ASSIGN_OR_RETURN(ReplyAttr reply, RequireAttrOrRemoved(state, id));
  ASSIGN_OR_RETURN(reply, FreshAttr(state, id, reply));
  // The kernel calls opendir(), not open(), on a directory, so this would
  // only trip on a row that changed type out from under a stale nodeid.
  RET_CHECK(!S_ISDIR(reply.attr.st.st_mode))
      << "Open on directory inode " << id;
  // See Init()'s comment: FUSE_CAP_ATOMIC_O_TRUNC is deliberately not
  // granted, so the kernel strips O_TRUNC from the OPEN and truncates with
  // its own SETATTR(size=0) right after it, instead of folding the
  // truncate into this call.
  RET_CHECK(!(open_flags & O_TRUNC))
      << "O_TRUNC open reached DirCacheFS::Open for inode " << id;

  // One shared backing fd is registered for every open of this inode,
  // whatever access mode each one asks for (see BackingFile's comment):
  // reuse it if some other open of `id` is already outstanding, else
  // create it fresh.
  Held<BackingFile> file = open_files_.FileOf(id);
  bool writable = (open_flags & O_ACCMODE) != O_RDONLY;
  const bool shared = file != nullptr;
  if (!shared) {
    // Unknown on read (russ, 2026-12-19): the kernel may read the file from
    // the reply on, so its attributes are unknown before, and its
    // held_inodes row records the hold (OpenMarkCode; design.md, "Access
    // times"). A writable open's phase 1 (BeginWriting) stands for the
    // hold. Whether there is a row to hold is the row's to say (HoldInode
    // writes nothing for an inode with none), not removed_'s: a removed
    // object whose row came back before its settle has one. After the
    // reopen, whose identity check may record what changed behind dcfs's
    // back (ReconcileAttrs: a fill, then the open, as the model allows).
    ASSIGN_OR_RETURN(BackingFile made, MakeBackingFile(state, id));
    AnswerMark mark(ctx_.answers, id);
    if (!writable) {
      // If it fails, there is no open: the passthrough registration goes with
      // the descriptor.
      RETURN_IF_ERROR(holds_.HoldForReading(mark, id, /*joins=*/false));
    }
    file = open_files_.Add(id, std::move(made));
    CountOpen(mark, id, *file);
  } else {
    // Counted before each wait from here on: a last close amid one leaves the
    // file to this open.
    CountOpen(AnswerMark(ctx_.answers, id), id, *file);
  }
  // Whether this open may write is the backing filesystem's call at open
  // time (an immutable or append-only file, step 23.4's chattr, or a
  // read-only filesystem; the kernel's own check sees no such flag on a
  // FUSE inode), so each writable open asks it, by an open of its own: a
  // flag may be newer than the opens there are, set through dcfs or behind
  // its back (review L-b). (Found by copy_test: after a chattr +i, a writable
  // open succeeded and wrote.)
  absl::Status allowed = absl::OkStatus();
  WriteDescriptor brought;
  if (writable) {
    absl::StatusOr<WriteDescriptor> reopened =
        ReopenToWrite(state, *file, open_flags);
    allowed = reopened.status();
    if (reopened.ok()) brought = *std::move(reopened);
  } else if (shared) {
    // An open joining a hold that no writer keeps finds its held_inodes
    // row, or writes it (the last writer's leaving could not: Release), as
    // the writer's leaving would have (formal/dcfs_atime.tla, FOpen). With
    // a writer, FileHolds::Reconcile leaves the row as it is.
    allowed = holds_.HoldForReading(AnswerMark(ctx_.answers, id), id,
                                    /*joins=*/true);
  }
  if (!allowed.ok()) {
    file.LetGo();
    GiveBackFailedOpen(state, AnswerMark(ctx_.answers, id), id,
                       /*writable=*/false, HoldRow::kNotWritten);
    return allowed;
  }
  std::optional<int32_t> backing_id = IdOf(*file);
  if (writable) {
    CountWriter(state, id, *file, std::move(brought));
    // The source let the file be opened for writing (as MutationReturned).
    ctx_.source_read_only_at_start = false;
    // Phase 1 for every write the kernel will make through the passthrough
    // fd, before the open is replied to: a crash while it is open leaves
    // "unknown", never the pre-write size/mtime marked current.
    AnswerMark mark(ctx_.answers, id);
    if (absl::Status status = BeginWriting(mark, id); !status.ok()) {
      // The open is failing, so no Release will ever come for it.
      file.LetGo();
      GiveBackFailedOpen(state, mark, id, writable, HoldRow::kNotWritten);
      return status;
    }
    // The kernel keeps the attributes it cached at a writable open
    // (fs/fuse/file.c:fuse_open, Linux v7.3-rc7), and a writable MAP_SHARED
    // mapping of the file then changes its modify fields with no request,
    // marking only the access time (fs/fuse/passthrough.c:
    // fuse_passthrough_mmap's fuse_file_accessed): dropped, after
    // BeginWriting, so that every reply from here on carries the writer's
    // zero timeout (formal/kcache.tla's drop_at_open;
    // known_bugs/kcache_drop_before_change is a drop made before it). What
    // is pinned is that a mapping's store changes the file; the rest is read.
    // Pinned: MappingFactsTest.AStoreIntoAHoleMovesTheBlocksTheMtimeAndTheCtime
    DropKernelAttrs(std::to_array({id}), "Open");
  }

  // The reply sets no keep_cache or direct_io (OpenReply carries neither): a
  // passthrough open must drop any stale page cache for this file, and
  // passthrough requires the default cache mode, which the declined path
  // benefits from too, with the normal page cache like any other file.
  OpenReply opened = OpenReplyOf(backing_id, writable);

  opened.fh = open_files_.Open(
      OpenFile{.ino = id,
               .writable = writable,
               .sync_flags = open_flags & O_SYNC,
               .write_errors_seen = SampleWriteError(ctx_, id)});

  // Before the reply, after which the program may close it again.
  opened_file = SharedFdOf(id);
  return req.ReplyOpen(opened);
}

namespace {

// Whether a file has the size and the times of its last change in `is` that it
// had in `was`: nothing has been stored to it between the two.
bool SameContent(absl::optional_ref<const struct statx> was,
                 const struct statx &is) {
  auto same = [](const struct statx_timestamp &a,
                 const struct statx_timestamp &b) {
    return a.tv_sec == b.tv_sec && a.tv_nsec == b.tv_nsec;
  };
  return was.has_value() && is.stx_mask != 0 && was->stx_size == is.stx_size &&
         same(was->stx_mtime, is.stx_mtime) &&
         same(was->stx_ctime, is.stx_ctime);
}

// `mark`, made now if it is not.
AnswerMark &MarkUnlessMarked(std::optional<AnswerMark> &mark,
                             ChangeClock &answers, InodeId id) {
  if (!mark.has_value()) mark.emplace(answers, id);
  return *mark;
}

}  // namespace

struct statx DirCacheFS::AttrsAtLastWriterEnd(Request &request, InodeId id,
                                              const FileDescriptor &fd) {
  if (removed_.Contains(id)) return {};
  absl::StatusOr<struct statx> read = ReadAttrsFromFd(ctx_, request, id, fd);
  if (read.ok()) return *read;
  LOG(WARNING) << "Release: could not read the attributes of inode " << id
               << " from its open fd: " << read.status();
  return {};
}

HeldFd DirCacheFS::EndFile(Request &request, const AnswerMark &mark, InodeId id,
                           Held<BackingFile> file, bool writes,
                           struct statx released,
                           std::optional<absl::StatusOr<CachedAttr>> attr) {
  auto still_last = [&file, then = file->changes] {
    return file->changes == then;
  };
  // The last release ends the hold and records what the kernel's reads and
  // writes through passthrough left. The file's last name may have become one
  // of the NFS client's, which the read here counts and the row does not
  // (MostLinksAfterRemoval).
  bool has_no_name = HasNoName(id);
  EndLastOpen(request, mark, id, file->fd, writes, ReleasedXattrsWanted(id),
              still_last, released);
  if (!still_last()) return {};

  // Row lifetime (see ReadRemoval): the last dcfs open of a file
  // whose last link is gone takes the row with it. A row whose attributes
  // are current has nlink > 0 (WriteAttrs never marks nlink 0
  // current), so only an unknown one needs a look: the row is deleted if
  // the last release's statx (FillReleasedAttrs) says nlink 0. If that
  // statx failed the row is kept (a later access re-stats it; a leftover
  // row for a vanished file is harmless, deleting a live one is not). A
  // row that is already gone (invalidated meanwhile) has nothing left to
  // delete.
  bool delete_row = false;
  if (!attr.has_value()) attr = GetAttr(ctx_, id);
  if (attr->ok() && !(*attr)->valid && released.stx_mask != 0) {
    delete_row = released.stx_nlink == 0 || has_no_name;
  }
  if (!attr->ok() && !absl::IsNotFound(attr->status())) {
    LOG(WARNING) << "Release: could not read the cached attributes of inode "
                 << id << ", keeping its row: " << attr->status();
  }

  // Erasing drops the BackingFile, which ends its passthrough registration, and
  // whose FileDescriptor closes our own fd (the kernel took its own reference
  // to the backing file back in PassthroughRegistrar, independent of this one)
  // -- unless the file is gone and the kernel still holds its nodeid: then the
  // fd is kept for the removed record (RetireRemoved).
  HeldFd held;
  if (delete_row) {
    held = HeldFd(file->fd);
  } else {
    HoldUntilForget(request, mark, id, file->fd);
    if (!still_last()) return {};
  }
  file.LetGo();
  open_files_.Erase(id);
  return held;
}

bool DirCacheFS::HasWriter(InodeId id) const {
  Held<const BackingFile> file = open_files_.FileOf(id);
  return file != nullptr && file->writable_refs > 0;
}

void DirCacheFS::RetireClosed(Request &request, InodeId id, HeldFd held) {
  if (held == nullptr) return;
  if (absl::Status retired = RetireRemoved(request, id, held); !retired.ok()) {
    LOG(WARNING) << "Release: could not delete the row of unlinked inode " << id
                 << ": " << retired;
    deletes_.NoteRefused(id, std::move(held));
  }
}

absl::Status DirCacheFS::Release(Request &state, FuseRequest &req,
                                 InodeId /*ino*/,
                                 const ReleaseRequest &request) {
  // The kernel ignores RELEASE errors, so nothing below may skip any of
  // this open's bookkeeping: the open-file entry is always dropped, the
  // refcounts always decremented, and on the last reference the
  // passthrough registration and our fd are always closed. Cache
  // failures along the way are logged at WARNING and leave the
  // attributes unknown (to repopulate on the next access); the reply is
  // always 0. Only a broken internal invariant (RET_CHECK) returns early.
  ASSIGN_OR_RETURN(OpenFiles::Found found, open_files_.Find(request.fh));
  InodeId id = found.open.ino;
  bool writable = found.open.writable;
  BackingFile &backing_file = *found.file;
  RETURN_IF_ERROR(open_files_.Close(request.fh));
  // What this release read of the file, if it did (the last release's
  // record, or the last writable release's read): stx_mask 0 if not.
  struct statx released{};
  // Its row: a last writer's release reads it before it ends the writes and
  // changes none of its attributes after; any other last release, once its
  // record is made.
  std::optional<absl::StatusOr<CachedAttr>> attr;
  bool last = backing_file.refs == 0;
  // Whether no other open of the file began or ended since.
  auto alone = [&backing_file, then = backing_file.changes] {
    return backing_file.changes == then;
  };
  if (last) EndWriteErrors(ctx_, id);
  bool writes_end = writable && backing_file.writable_refs == 0;
  // One mark, over every change of a set that this release makes
  // (Context::answers). Over its reads of the source no more shows than is
  // known:
  // - after EndWriting the attributes are unknown, and the timeout zero while
  //   written_ has the file or it is removed;
  // - until EndLastOpen's record, they are unknown by the row or by the
  //   unmarked hold, which goes after it (MarkRecorded);
  // - over HoldUntilForget's reopen the file is still in open_files_, whose
  //   descriptor an answer reads through (UnseenFdOf).
  std::optional<AnswerMark> mark;
  if (writes_end) {
    // Another's, if one opens the file for writing during a wait.
    std::optional<struct statx> before_writes =
        std::exchange(backing_file.before_writes, std::nullopt);
    // For the row lifetime below, at the last release: a read of the
    // still-open shared fd (the last writer's release records no attributes:
    // its written hold keeps them unknown until the kernel's last FORGET).
    if (last) released = AttrsAtLastWriterEnd(state, id, backing_file.fd);
    // After that: over NFS a stat sends the data that is left.
    absl::Status unheard = UnheardWriteError(ctx_, state, backing_file.fd);
    // (If another open came and went amid that wait, this notes an error for a
    // removed file that nobody has open: a note too many, and no wrong answer.)
    RecordWriteError(id, unheard, last && alone());
    // Its xattrs, while the file still counts as open for writing: only then
    // may a capability it has not got be recorded (MayRecordCapability). Not
    // of a file whose row is gone, or goes with this release (no link left).
    attr = GetAttr(ctx_, id);
    if (attr->ok() && (released.stx_mask == 0 || released.stx_nlink > 0)) {
      RecordReleasedXattrs(state, id, backing_file.fd);
    }
    // The end of the passthrough writes (see BeginWriting), first, for the
    // fill guards (EndWriting): a fill that read the attributes before the
    // last writes must not record them, and a sync point whose syncfs began
    // before them must not clear the dirty row (formal/dcfs_atime.tla:
    // EndWriting before the held fill).
    //
    // An open for writing that stored nothing (many programs open so and only
    // read) drives no sync point: it would send an empty flush to a disk that
    // may sleep. Its row stays, so a store that the times do not show, on a
    // filesystem with a coarse clock, costs no more than a later sync.
    mark.emplace(ctx_.answers, id);
    bool stored = !last || !SameContent(before_writes, released);
    last = last && alone();
    if (alone() || !HasWriter(id)) {
      EndWriting(*mark, id, stored);
    } else if (stored) {
      // The writes go on, and what the next writer ends with says nothing of
      // these.
      NoteMutationRow(ctx_);
    }
    // A reader keeps the file held: from now on a sync point may clear its
    // row, so the hold gets its held_inodes row, with no copy (the writes
    // moved the attributes), unless it has one (WriterLeavesMarkCode). If
    // that write fails, the mutation's dirty row stays until a reconcile
    // writes it: at a request's end (ReconcileUnmarked), or the next open
    // that joins the hold (OpenInode).
    if (!last) {
      if (absl::Status marked = holds_.Reconcile(*mark, id); !marked.ok()) {
        LOG(ERROR) << "Release: could not record that inode " << id
                   << " stays held for reading after its last writer: "
                   << marked;
      }
    }
  }
  // A release that leaves another open only drops its count (FReleaseFrom).
  if (!last) {
    mark.reset();
    // The revalidation model's ReleaseF (formal/reval.tla).
    ctx_.events->FileReleased(ctx_, id, writable, SharedFdOf(id));
    NoteLifetime(id, LifetimeStep::kReleased, writable ? 1 : 0);
    return req.ReplyErrno(0);
  }
  HeldFd gone =
      EndFile(state, MarkUnlessMarked(mark, ctx_.answers, id), id,
              std::move(found.file), writes_end, released, std::move(attr));
  mark.reset();
  ctx_.events->FileReleased(ctx_, id, writable, SharedFdOf(id));
  RetireClosed(state, id, std::move(gone));
  // The lifetime model's Release (formal/lifetime.tla), after the
  // retirement.
  NoteLifetime(id, LifetimeStep::kReleased, writable ? 1 : 0);
  return req.ReplyErrno(0);
}

absl::Status DirCacheFS::Create(Request &state, FuseRequest &req,
                                InodeId parent, const CreateRequest &request) {
  if (IsStub(parent)) return RefuseStub(req, parent, "create");
  std::string_view name = request.name;
  int open_flags = static_cast<int>(request.flags);

  // Phase 2 here also creates the new file, with the caller's flags. That fd
  // is used only to create/truncate the file; it is not kept -- once
  // RecordNewChild (below) has probed the result, a fresh shared backing
  // descriptor for the inode is opened via MakeBackingFile, exactly like
  // Open()'s, so a concurrent Open()/Create() of the same inode later
  // reuses it regardless of what access mode this call asked for; or, if
  // dcfs has the inode open already (a name a hard link made behind its
  // back), the create joins that one (below).
  //
  // A writable create is phase 1 of the passthrough writes that follow, as
  // in Open(): RecordNewChild records the new row with its attributes
  // already marked unknown, in the same transaction, and BeginWriting runs
  // before the reply. RecordNewChild's MarkDirty is not enough: no fill
  // guard sees it, so a sync point while this create waits on a syscall
  // after it (the parent's refresh, MakeBackingFile) may clear the row, and
  // the writes after the reply would have none. BeginWriting's phase 1
  // makes the row dirty again, and lasts until the last release. Since step
  // 23.11 that phase 1 commits at normal durability while the row is still
  // in ctx.dirty.durable (RecordNewChild put it there: born dirty in the
  // same commit as the row), and with a WAL fsync only if a sync point in
  // the gap emptied that set.
  bool writable = (open_flags & O_ACCMODE) != O_RDONLY;
  ASSIGN_OR_RETURN(Credentials caller, CallerTheKernelJudged(req));
  absl::StatusOr<NewChild> made = CreateChild(
      state, parent, name,
      DiskRef<absl::Status(const Mutation &, const FileDescriptor &)>(
          [&](const Mutation &mutation, const FileDescriptor &parent_fd)
              ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) -> absl::Status {
                absl::Status status =
                    CreateAt(ctx_, state, mutation, caller, parent_fd, name,
                             open_flags, request.mode)
                        .status();
                bool may_be_there = (open_flags & O_EXCL) == 0;
                if (!may_be_there || StatusToErrno(status) != EEXIST) {
                  return status;
                }
                if (req.CallerIsShownAProgram(opts_.proc_dir)) {
                  return ErrnoToStatus(ELOOP, "The name to create is there");
                }
                return OpenFileAt(ctx_, state, mutation, caller, parent_fd,
                                  name, open_flags, request.kill_suidgid)
                    .status();
              }),
      &req, writable);
  // ELOOP: the kernel took the name for absent, and something is there. A
  // caller that asks again (AskedAgain) is to find and open it itself: dcfs
  // would follow a symlink in its own namespace, and wait for the other end of
  // a FIFO. Another caller gets a regular file that is there (OpenFileAt), and
  // of anything else is told that the name is there. (So is one that was shown
  // a program at first and no longer is.)
  if (StatusToErrno(made.status()) == ELOOP) {
    return ErrnoToStatus(EEXIST, "The name to create is there");
  }
  if (failed_make_.has_value() && StatusToErrno(failed_make_->error) == ELOOP) {
    failed_make_.reset();
  }
  ASSIGN_OR_RETURN(NewChild child, std::move(made));
  // The kernel sends CREATE only for a name it just found absent
  // (fs/namei.c:lookup_open, fs/fuse/dir.c:fuse_atomic_open; Linux
  // v7.3-rc7), so in-band the object is new. One dcfs has open is an
  // out-of-band change (unsupported; row F3013): a hard link put
  // behind dcfs in the place of what CreateAt made. Survived as such changes
  // are: one warning, then the create joins the open as OpenInode's shared path
  // does, leaving the other opens intact; refs and writable_refs go on
  // counting the opens the kernel holds (the checker's open-count).
  // Pinned: FuseAbsentNameFactsTest.CreateIsSentOnlyOfANameFoundAbsent
  bool joins = HasOpenFiles(child.id);
  if (joins) {
    LOG(WARNING) << "inode " << child.id
                 << ": out-of-band change on the backing filesystem "
                    "(unsupported): the created name "
                 << EscapeBytes(name) << " in directory " << parent
                 << " is a link, made behind dcfs, to a file dcfs has open; "
                    "joining its opens";
  }
  absl::StatusOr<std::optional<int32_t>> backing_id =
      CountCreatedOpen(state, child.id, open_flags, joins);
  if (!backing_id.ok()) {
    return CreatedButNotCompleted(parent, name, backing_id.status());
  }
  std::optional<AnswerMark> begun(std::in_place, ctx_.answers, child.id);
  if (absl::Status hold = HoldCreatedOpen(*begun, child.id, writable, joins);
      !hold.ok()) {
    GiveBackFailedOpen(state, *begun, child.id, writable,
                       HoldRow::kMaybeWritten);
    begun.reset();
    return CreatedButNotCompleted(parent, name, hold);
  }
  begun.reset();
  // After the BackingFile exists, so a writable create's still-unknown
  // attributes are served from its fd (RefreshAttrsOf), not a reopen; a
  // refresh that fails falls back to the probe's attributes.
  absl::StatusOr<EntryReply> entry =
      EntryAfterPhase2(state, child.id, /*fetched=*/{}, child.stx);
  if (!entry.ok()) {
    GiveBackFailedOpen(state, AnswerMark(ctx_.answers, child.id), child.id,
                       writable, HoldRow::kMaybeWritten);
    return CreatedButNotCompleted(parent, name, entry.status());
  }

  OpenReply opened = OpenReplyOf(*backing_id, writable);

  opened.fh = open_files_.Open(
      OpenFile{.ino = child.id,
               .writable = writable,
               .sync_flags = open_flags & O_SYNC,
               .write_errors_seen = SampleWriteError(ctx_, child.id)});

  entry->entry_timeout = NameTimeoutIn(state, req.nodeid(), *entry);
  SharedFd opened_file = SharedFdOf(child.id);
  RETURN_IF_ERROR(req.ReplyCreate(*entry, opened));
  CountLookup(child.id);
  // The revalidation model's OpenF (formal/reval.tla), of a new file or of
  // one it joins.
  ctx_.events->FileOpened(ctx_, child.id, open_flags, /*shared=*/joins,
                          absl::OkStatus(), opened_file);
  // The lifetime model's Create (formal/lifetime.tla); for a join of an
  // out-of-band link, a step the model does not have (no change behind
  // dcfs is in it).
  NoteLifetime(child.id, LifetimeStep::kCreated, writable ? 1 : 0);
  return absl::OkStatus();
}

absl::Status DirCacheFS::Tmpfile(Request &state, FuseRequest &req,
                                 InodeId parent,
                                 const TmpfileRequest &request) {
  if (IsStub(parent)) return RefuseStub(req, parent, "tmpfile");
  RETURN_IF_ERROR(registrar_.CheckDevice());
  int open_flags = static_cast<int>(request.flags);
  // Missing row -> ESTALE; see RequireAttr().
  RETURN_IF_ERROR(RequireAttr(parent).status());
  ASSIGN_OR_RETURN(Credentials caller, CallerTheKernelJudged(req));
  ASSIGN_OR_RETURN(FileDescriptor parent_fd,
                   OpenNode(ctx_, state, parent, O_RDONLY | O_DIRECTORY));
  ASSIGN_OR_RETURN(FileDescriptor fd, TmpfileAt(ctx_, state, caller, parent_fd,
                                                open_flags, request.mode));
  // The file's shared descriptor (a brand new inode cannot have another), as
  // MakeBackingFile's.
  BackingCall(state, "ReopenFd");
  ASSIGN_OR_RETURN(FileDescriptor shared, ReopenFd(fd, O_RDONLY | O_CLOEXEC));
  ASSIGN_OR_RETURN(NewChild child, RecordTmpfile(ctx_, state, fd));
  std::optional<BackingId> registered = registrar_.Register(shared);
  BackingFile made{.fd = HeldFd(std::move(shared)),
                   .backing_id = std::move(registered),
                   .writable_refs = 1,
                   .refs = 1};
  if (KeepsWriteFd(made)) made.write_fd = HeldFd(std::move(fd));
  // Closed before the reply, if it was not kept.
  fd = FileDescriptor();
  OpenReply opened = OpenReplyOf(IdOf(made), /*writable=*/true);
  open_files_.Add(child.id, std::move(made));
  std::optional<AnswerMark> begun(std::in_place, ctx_.answers, child.id);
  holds_.Hold(*begun, child.id);
  tmpfiles_.insert(child.id);
  // `mark` lasts over the close of the descriptor: nothing was written through
  // it, and nobody has been told of the file.
  auto undo = [&](const AnswerMark &mark) {
    EndWriting(mark, child.id, /*stored=*/true);
    open_files_.Erase(child.id);
    holds_.LetGo(mark, child.id);
    tmpfiles_.erase(child.id);
    written_.Take(mark, child.id);
    // The file goes with its only descriptor; so does its row (review L5).
    if (absl::Status forgotten = ForgetRemoved(child.id); !forgotten.ok()) {
      LogPhase3Failure("Tmpfile undo", forgotten);
      deletes_.NoteRefused(child.id, HeldFd());
    }
  };
  // Phase 1 for the writes the kernel will make through the passthrough
  // fd, as in Create (O_TMPFILE always asks for write access: open(2) fails
  // with EINVAL otherwise, fs/open.c:build_open_flags).
  // Pinned: RelinkFactsTest.ATmpfileGetsItsFirstNameAndNoneAfterIt
  if (absl::Status status = BeginWriting(*begun, child.id); !status.ok()) {
    undo(*begun);
    return status;
  }
  begun.reset();
  absl::StatusOr<EntryReply> entry = EntryFor(state, child.id);
  if (!entry.ok()) {
    undo(AnswerMark(ctx_.answers, child.id));
    return entry.status();
  }
  opened.fh = open_files_.Open(
      OpenFile{.ino = child.id,
               .writable = true,
               .sync_flags = open_flags & O_SYNC,
               .write_errors_seen = SampleWriteError(ctx_, child.id)});
  entry->entry_timeout = NameTimeoutIn(state, req.nodeid(), *entry);
  SharedFd opened_file = SharedFdOf(child.id);
  RETURN_IF_ERROR(req.ReplyCreate(*entry, opened));
  CountLookup(child.id);
  ctx_.events->FileOpened(ctx_, child.id, open_flags, /*shared=*/false,
                          absl::OkStatus(), opened_file);
  // The lifetime model's Tmpfile (formal/lifetime.tla).
  NoteLifetime(child.id, LifetimeStep::kTmpfile);
  return absl::OkStatus();
}

SharedFd DirCacheFS::SharedFdOf(InodeId id) const {
  Held<const BackingFile> file = open_files_.FileOf(id);
  if (file == nullptr) return {};
  using WriteFd = SharedFd::WriteFd;
  return {.held = true,
          .write_fd = file->write_fd == nullptr ? WriteFd::kNone
                      : file->write_fd_appends  ? WriteFd::kAppend
                                                : WriteFd::kPlain,
          .refs = file->refs,
          .writable_refs = file->writable_refs};
}

}  // namespace dcfs
