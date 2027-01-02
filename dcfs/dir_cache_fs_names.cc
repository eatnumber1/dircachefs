// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The requests that change names: MKNOD, MKDIR, SYMLINK, LINK, UNLINK, RMDIR
// and RENAME.

#include <fcntl.h>
#include <linux/stat.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/thread_annotations.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "bedrock/credentials.h"
#include "bedrock/escape.h"
#include "bedrock/fd.h"
#include "bedrock/ret_check.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/dir_cache_fs_internal.h"
#include "dcfs/disk_wait.h"
#include "dcfs/fuse_request.h"
#include "dcfs/hidden_files.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/open_files.h"
#include "dcfs/protocol_events.h"
#include "dcfs/removed_files.h"
#include "dcfs/rename_plan.h"
#include "fusewire/fuse_wire.h"

namespace dcfs {

std::optional<FileDescriptor> DirCacheFS::HoldForRemoval(Request &request,
                                                         InodeId id) {
  if (ctx_.filesystem.removal_renames_held_files) {
    written_.LoseName(id);
    return std::nullopt;
  }
  if (!lookups_.Counted(id).has_value()) return std::nullopt;
  absl::StatusOr<FileDescriptor> fd =
      OpenNode(ctx_, request, id, O_PATH | O_NOFOLLOW);
  if (!fd.ok()) {
    LOG(WARNING) << "inode " << id << " is about to be removed but cannot "
                 << "be held for the kernel's remaining references to it, "
                 << "which will get ESTALE: " << fd.status();
    return std::nullopt;
  }
  return *std::move(fd);
}

std::optional<FileLosingName> DirCacheFS::BeforeRemoval(InodeId directory,
                                                        InodeId id) {
  if (!ctx_.hidden_files.has_value()) return std::nullopt;
  absl::StatusOr<CachedAttr> row = GetAttr(ctx_, id);
  absl::StatusOr<CachedAttr> directory_row = GetAttr(ctx_, directory);
  if (row.ok() && directory_row.ok()) {
    return FileLosingName{.id = id,
                          .before = *std::move(row),
                          .directory = *std::move(directory_row),
                          .is_open = HasOpenFiles(id)};
  }
  // A rename to a new name replaces nothing.
  if (!absl::IsNotFound(row.status())) {
    LOG(WARNING) << "could not read the rows of inode " << id
                 << ", which may be about to lose a name, and of its directory "
                 << directory << ": " << row.status() << ", "
                 << directory_row.status();
  }
  return std::nullopt;
}

void DirCacheFS::HoldByHiddenName(Request &request,
                                  const HiddenFiles &hidden_files,
                                  const FileLosingName &file,
                                  std::optional<FileDescriptor> &held) {
  std::vector<NameInDirectory> names =
      hidden_files.NamesOf(file.before.backing_ino);
  if (names.empty() || !lookups_.Counted(file.id).has_value()) return;
  absl::StatusOr<FileDescriptor> fd = OpenHidden(ctx_, request, names.front());
  if (fd.ok()) {
    held = *std::move(fd);
  } else {
    LOG(WARNING) << "removed inode " << file.id
                 << " cannot be held for the kernel's remaining references to "
                    "it, which will get ESTALE: "
                 << fd.status();
  }
}

absl::Status DirCacheFS::RemoveName(
    Request &request, const Mutation &mutation, const Credentials &caller,
    InodeId parent, std::string_view name, InodeId child, bool is_dir,
    absl::optional_ref<const FileLosingName> file,
    std::optional<FileDescriptor> &held) {
  auto unlink = [&](int flags) ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
    return UnlessDone(
        ctx_, request, parent, name,
        UnlinkAt(ctx_, request, mutation, caller, parent, name, flags));
  };
  if (is_dir) {
    return RemoveDirectory(
        request, parent, file,
        DiskRef<absl::Status()>(
            [&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return unlink(AT_REMOVEDIR);
            }));
  }
  if (!ctx_.hidden_files.has_value() || !file.has_value()) {
    return unlink(0);
  }
  HiddenFiles &hidden_files = *ctx_.hidden_files;
  if (MayUnlinkPlainly(hidden_files, parent, name, file->before, child)) {
    return unlink(0);
  }
  hidden_files.BeginChange();
  absl::Cleanup end = [&hidden_files] { hidden_files.EndChange(); };
  ASSIGN_OR_RETURN(bool hidden, HideAt(ctx_, request, mutation, hidden_files,
                                       caller, parent, name, *file));
  if (!hidden) return unlink(0);
  HoldByHiddenName(request, hidden_files, *file, held);
  return absl::OkStatus();
}

absl::Status DirCacheFS::RemoveDirectory(
    Request &request, InodeId parent,
    absl::optional_ref<const FileLosingName> directory,
    DiskRef<absl::Status()> remove) {
  if (!ctx_.hidden_files.has_value()) return remove();
  if (!directory.has_value()) {
    AllAnswerMark every(ctx_.fills);
    return remove();
  }
  Mutation number =
      BeginGuardsOnly(ctx_, {{GuardOfNumber(directory->before.backing_ino)}});
  absl::Status removed = remove();
  HiddenFiles &hidden_files = *ctx_.hidden_files;
  // A server may say either of a rename over it.
  if (CarriedErrno(removed) == ENOTEMPTY || CarriedErrno(removed) == EEXIST) {
    absl::StatusOr<bool> emptied =
        EmptyOfHiddenNames(request, hidden_files, parent, *directory);
    LogIfFailed(emptied.status(),
                "taking the hidden names of removed files out of a directory");
    if (!emptied.value_or(false)) return removed;
    removed = remove();
  }
  if (!removed.ok()) return removed;
  std::vector<InodeId> files = hidden_files.EndSuspicion(
      hidden_files.MarkSuspected(ctx_.answers, directory->id), directory->id);
  // What a fill read while they were suspect may have had the client's name.
  // (The directory has the mutation that removed it.)
  BeginGuardsOnly(ctx_, files).End();
  // Else each run would leave a note of every directory that it removed.
  absl::StatusOr<AttrAndHandle> row = GetAttrAndHandle(ctx_, directory->id);
  LogIfFailed(
      row.ok() ? hidden_files.ForgetDirectory(row->handle) : row.status(),
      "forgetting the note of a removed directory");
  return removed;
}

absl::StatusOr<bool> DirCacheFS::EmptyOfHiddenNames(
    Request &request, HiddenFiles &hidden_files, InodeId parent,
    const FileLosingName &directory) {
  ASSIGN_OR_RETURN(std::optional<std::vector<HiddenFiles::HiddenName>> names,
                   OnlyHiddenNamesIn(ctx_, request, directory.id));
  if (!names.has_value()) return false;
  hidden_files.BeginChange();
  absl::Cleanup end = [&hidden_files] { hidden_files.EndChange(); };
  // The directories' rows are unknown for the removal already.
  DropKernelAttrs(std::to_array({parent, directory.id}),
                  "the move of hidden names");
  RETURN_IF_ERROR(
      KeepTimeOf(ctx_, request, hidden_files, directory.id, directory.before));
  RETURN_IF_ERROR(
      KeepTimeOf(ctx_, request, hidden_files, parent, directory.directory));
  std::vector<HiddenFiles::HiddenName> waiting =
      hidden_files.WaitingIn(directory.id);
  // Those that no program needs first, whatever becomes of the others.
  absl::c_stable_partition(*names, [&](const HiddenFiles::HiddenName &name) {
    return absl::c_linear_search(waiting, name);
  });
  for (const HiddenFiles::HiddenName &hidden : *names) {
    ASSIGN_OR_RETURN(
        Mutation mutation,
        BeginHiddenNameChange(ctx_, /*directories=*/{}, hidden.ino));
    absl::Cleanup end_mutation = [&mutation] { mutation.End(); };
    DropKernelAttrs(mutation.Ids(), "the move of a hidden name");
    absl::Status changed =
        absl::c_linear_search(waiting, hidden)
            ? RemoveHiddenAt(ctx_, request, mutation, hidden_files, hidden.ino,
                             hidden.name)
            : MoveHiddenTo(ctx_, request, mutation, hidden_files, hidden,
                           parent);
    AskForNameOfClient(directory.id, mutation.Ids());
    RETURN_IF_ERROR(changed);
  }
  return true;
}

absl::Status DirCacheFS::RenameName(
    Request &request, const Mutation &mutation, const Credentials &caller,
    const RenamedNames &names, unsigned int flags, const RenamePlan &plan,
    absl::optional_ref<const FileLosingName> dst,
    std::optional<FileDescriptor> &held_dst) {
  auto rename = [&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
    return UnlessDone(
        ctx_, request, names.parent, names.name,
        RenameAt(ctx_, request, mutation, caller, names.parent, names.name,
                 names.newparent, names.newname, flags));
  };
  // NFS refuses each flag.
  if (!ctx_.hidden_files.has_value() || flags != 0 || !plan.replaced) {
    return rename();
  }
  // It may be a directory.
  if (!dst.has_value()) {
    return RemoveDirectory(request, names.newparent, std::nullopt,
                           DiskRef<absl::Status()>(rename));
  }
  absl::Cleanup ask = [&] {
    AskForNameOfClient(names.newparent, std::to_array({dst->id}));
  };
  if (S_ISDIR(dst->before.st.st_mode)) {
    return RemoveDirectory(request, names.newparent, dst,
                           DiskRef<absl::Status()>(rename));
  }
  HiddenFiles &hidden_files = *ctx_.hidden_files;
  hidden_files.BeginChange();
  absl::Cleanup end = [&hidden_files] { hidden_files.EndChange(); };
  RETURN_IF_ERROR(
      ReplaceAt(ctx_, request, mutation, hidden_files, caller, names, *dst));
  HoldByHiddenName(request, hidden_files, *dst, held_dst);
  return absl::OkStatus();
}

namespace {

// A removed object's attributes read through `fd`, a descriptor on it
// (ReadRemoval's: an open's, or the one held across the removal).
absl::StatusOr<RemovedRead> ReadThrough(Context &ctx, Request &request,
                                        InodeId id, const FileDescriptor &fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ASSIGN_OR_RETURN(struct statx stx, ReadPhase3Attrs(ctx, request, id, fd));
  return RemovedRead{.stx = stx};
}

}  // namespace

uint32_t DirCacheFS::MostLinksAfterRemoval(InodeId id) const {
  constexpr uint32_t kAny = std::numeric_limits<uint32_t>::max();
  if (!ctx_.hidden_files.has_value()) return kAny;
  absl::StatusOr<CachedAttr> row = GetAttr(ctx_, id);
  LogPhase3Failure("a removal", row.status());
  if (!row.ok() || row->st.st_nlink == 0) return kAny;
  return static_cast<uint32_t>(row->st.st_nlink - 1);
}

bool DirCacheFS::ReadRemoved(Request &request, Removal &removal, InodeId parent,
                             bool is_dir, std::string_view op,
                             uint32_t most_links) {
  // A directory has exactly one link that matters here and no open-file
  // state in dcfs (Opendir keeps nothing), so the backing rmdir removed it
  // for good; its (necessarily empty) children cascade away with it. Below a
  // mountpoint name a native program may have put another at the name just
  // before, so it is read as a file is: its link count is 0 only if it is gone.
  // Pinned: HeldDescriptorFactsTest.OnlyARemovedDirectorysLinkCountIsZero
  if (is_dir && !ctx_.mountpoints.Below(parent)) {
    removal.fate = Removal::Fate::kRetire;
    return true;
  }
  // While dcfs has the file open, that fd is the reliable way to stat it
  // (the kernel and NFS clients may keep using the nodeid, and passthrough
  // keeps the backing file alive), and the row stays.
  HeldFd open_fd = OpenFdOf(removal.id);
  bool open = open_fd != nullptr;
  // Else the descriptor held across the removal still reaches the object,
  // whether or not links remain; else its handle, unless it is gone.
  absl::optional_ref<const FileDescriptor> fd =
      open ? absl::optional_ref<const FileDescriptor>(*open_fd)
           : absl::optional_ref<const FileDescriptor>(removal.held);
  absl::StatusOr<RemovedRead> read =
      fd.has_value() ? ReadThrough(ctx_, request, removal.id, *fd)
                     : ReadRemovedAttrs(ctx_, request, removal.id);
  if (read.ok() && read->stx.has_value()) {
    read->stx->stx_nlink = std::min(read->stx->stx_nlink, most_links);
  }
  if (read.ok()) {
    // Not open with no link left: gone but for a held descriptor (or
    // something outside dcfs pins the inode, but nothing reaches it through
    // dcfs any more). The row is retired.
    if (!open && read->stx.has_value() && read->stx->stx_nlink == 0) {
      removal.fate = Removal::Fate::kRetire;
      return true;
    }
    // An open object: the attributes kept unknown while its link count is 0
    // (WriteAttrs), the row kept until its last release.
    if (read->stx.has_value()) {
      removal.fate = Removal::Fate::kAttrs;
      removal.stx = *read->stx;
      return true;
    }
    removal.stale = read->stale;
  } else {
    LogPhase3Failure(op, read.status());
  }
  return false;
}

void DirCacheFS::ReadRemoval(Request &request, Removal &removal, InodeId parent,
                             bool is_dir, std::string_view op) {
  if (ReadRemoved(request, removal, parent, is_dir, op,
                  MostLinksAfterRemoval(removal.id))) {
    return;
  }
  // A directory's count is not of its names. A leftover row is harmless.
  if (is_dir) return;
  // Not read: its handle no longer decodes, which says nothing by itself
  // (xfs and btrfs answer ESTALE for an inode they cannot read), or the read
  // failed. The removal took one link all the same, and the row's count is
  // never below the object's (schema.sql, inodes.nlink): with one or none
  // left on it the object is gone, or lives on only through dcfs's open.
  absl::StatusOr<CachedAttr> row = GetAttr(ctx_, removal.id);
  // A row that cannot be read stays: a leftover one is harmless.
  LogPhase3Failure(op, row.status());
  bool last = row.ok() && row->st.st_nlink <= 1;
  removal.fate = last && OpenFdOf(removal.id) == nullptr
                     ? Removal::Fate::kRetire
                     : Removal::Fate::kCountOff;
}

absl::Status DirCacheFS::RecordRemoval(const Mutation &mutation,
                                       Removal &removal, std::string_view op) {
  switch (removal.fate) {
    case Removal::Fate::kRetire:
      return Phase3Step(ctx_, op,
                        [&] { return DeleteRemovedRow(removal.id, removal); });
    case Removal::Fate::kAttrs:
      return Phase3Step(ctx_, op, [&] {
        return RecordPhase3Attrs(ctx_, mutation, removal.id, removal.stx);
      });
    case Removal::Fate::kCountOff:
      return Phase3Step(ctx_, op,
                        [&] { return CountLinkOff(ctx_, removal.id); });
    case Removal::Fate::kNothing:
      return absl::OkStatus();
  }
  return absl::OkStatus();
}

void DirCacheFS::SettleRemoval(AnswerMark mark, Request &request,
                               Removal &removal, bool recorded) {
  // `mark` lasts over the calls on the source in here. The deletion of a
  // retired object has committed: its record is kept first, so that at each
  // of them the nodeid has its row or its record, and the sets are as they
  // stay.
  if (removal.fate == Removal::Fate::kRetire && recorded && removal.retired) {
    RetiredInMemory(mark, request, removal.id, removal.retired_row,
                    HeldFd(std::move(removal.held)));
    RetryRefusedDeletes(request);
    return;
  }
  // Before this one is noted, so that it waits for the next removal.
  RetryRefusedDeletes(request);
  if (removal.fate == Removal::Fate::kNothing && removal.held.has_value()) {
    deletes_.NoteUnread(removal.id, *std::move(removal.held));
    return;
  }
  if (removal.fate != Removal::Fate::kRetire) return;
  deletes_.NoteRefused(removal.id, HeldFd(std::move(removal.held)));
}

absl::Status DirCacheFS::Mknod(Request &request, FuseRequest &req,
                               InodeId parent, std::string_view name,
                               mode_t mode, dev_t rdev) {
  if (IsStub(parent)) return RefuseStub(req, parent, "mknod");
  ASSIGN_OR_RETURN(Credentials caller, CallerTheKernelJudged(req));
  // bind(2) of a Unix socket does not make its call again.
  // Pinned: FuseAbsentNameFactsTest.AFailedBindIsNotRepeatedAndLeavesTheNameAbsent
  bool repeats = !S_ISSOCK(mode);
  ASSIGN_OR_RETURN(
      NewChild child,
      CreateChild(
          request, parent, name,
          DiskRef<absl::StatusOr<NameWas>(const Mutation &,
                                          const FileDescriptor &)>(
              [&](const Mutation &mutation, const FileDescriptor &parent_fd)
                  ABSL_EXCLUSIVE_LOCKS_REQUIRED(
                      kMayWaitForDisk) -> absl::StatusOr<NameWas> {
                    RETURN_IF_ERROR(MknodAt(ctx_, request, mutation, caller,
                                            parent_fd, name, mode, rdev));
                    return NameWas::kAbsent;
                  }),
          repeats ? &req : nullptr));
  // The object exists: a refresh that fails falls back to its probe's
  // attributes rather than failing the create, and a reply that still
  // cannot be made is EEXIST (CreatedButNotCompleted).
  absl::StatusOr<EntryReply> entry =
      EntryAfterPhase2(request, child.id, /*fetched=*/{}, child.stx);
  if (!entry.ok()) {
    return CreatedButNotCompleted(parent, name, entry.status());
  }
  return ReplyEntry(request, req, *entry);
}

absl::Status DirCacheFS::Mkdir(Request &request, FuseRequest &req,
                               InodeId parent, std::string_view name,
                               mode_t mode) {
  if (IsStub(parent)) return RefuseStub(req, parent, "mkdir");
  ASSIGN_OR_RETURN(Credentials caller, CallerTheKernelJudged(req));
  ASSIGN_OR_RETURN(
      NewChild child,
      CreateChild(
          request, parent, name,
          DiskRef<absl::StatusOr<NameWas>(const Mutation &,
                                          const FileDescriptor &)>(
              [&](const Mutation &mutation, const FileDescriptor &parent_fd)
                  ABSL_EXCLUSIVE_LOCKS_REQUIRED(
                      kMayWaitForDisk) -> absl::StatusOr<NameWas> {
                    RETURN_IF_ERROR(MkdirAt(ctx_, request, mutation, caller,
                                            parent_fd, name, mode));
                    return NameWas::kAbsent;
                  }),
          &req));
  // The object exists: a refresh that fails falls back to its probe's
  // attributes rather than failing the create, and a reply that still
  // cannot be made is EEXIST (CreatedButNotCompleted).
  absl::StatusOr<EntryReply> entry =
      EntryAfterPhase2(request, child.id, /*fetched=*/{}, child.stx);
  if (!entry.ok()) {
    return CreatedButNotCompleted(parent, name, entry.status());
  }
  return ReplyEntry(request, req, *entry);
}

// Unlink, Rmdir and Rename never call fuse_lowlevel_notify_inval_entry():
// the kernel itself drops its dentries for every name these ops touch
// (d_delete/d_move on success), and picks up the changed nlink/ctime of the
// inodes involved from the attributes our subsequent LOOKUP/GETATTR replies
// carry. Under the exclusive-access model nothing else can have changed
// those names behind the kernel's back, so there is nothing left for dcfs
// to invalidate in the kernel.

absl::Status DirCacheFS::Unlink(Request &request, FuseRequest &req,
                                InodeId parent, std::string_view name) {
  return RemoveChild(request, req, parent, name, /*is_dir=*/false);
}

absl::Status DirCacheFS::Rmdir(Request &request, FuseRequest &req,
                               InodeId parent, std::string_view name) {
  return RemoveChild(request, req, parent, name, /*is_dir=*/true);
}

absl::Status DirCacheFS::RemoveChild(Request &request, FuseRequest &req,
                                     InodeId parent, std::string_view name,
                                     bool is_dir) {
  if (IsStub(parent)) {
    return RefuseStub(req, parent, is_dir ? "rmdir" : "unlink");
  }
  RETURN_IF_ERROR(PrepareNames(request, {{parent, name}}));
  ASSIGN_OR_RETURN(Credentials caller, CallerTheKernelJudged(req));

  // The child's id is needed for phase 3 (its row's fate depends on its
  // remaining link count), so an uncached name is resolved first. Phase 1
  // marks it unknown, and the unlinkat removes the same object: only a
  // change of the parent's entries changes what the name holds, and every
  // one takes the parent's lock, which the kernel holds from before it sent
  // this request until the reply (Linux v7.3-rc7 fs/namei.c:
  // filename_unlinkat's and filename_rmdir's start_dirop). Phase 1 refuses
  // nothing (the invariant checker's no-phase-1-refusal).
  // Pinned: FuseDirectoryLockFactsTest.NoOtherChangeIsSentBeforeTheReply
  // Pinned: PassthroughRightsFactsTest.NoOtherChangeIsSentWhileRmdirWaits
  ASSIGN_OR_RETURN(LookupResult child,
                   LookupOrPopulate(ctx_, request, parent, name));
  // Model: UnlinkPhase1's ENOENT branch, if not found.
  ctx_.events->NameResolved(ctx_, parent, name,
                            child.kind != LookupResult::Kind::kNegative);
  if (child.kind == LookupResult::Kind::kNegative) {
    return req.ReplyErrno(ENOENT);
  }
  // A boundary stub: EBUSY, as for removing a mount point (review L2).
  if (child.kind == LookupResult::Kind::kRefused) {
    return RefuseStub(req, child.id, is_dir ? "rmdir" : "unlink", EBUSY);
  }
  RET_CHECK_EQ(child.kind, LookupResult::Kind::kFound);
  std::vector<std::string> names = {std::string(name)};
  std::optional<FileLosingName> before = BeforeRemoval(parent, child.id);

  // Phase 1: mark (parent, name) unknown and mark the attributes that are
  // about to change (the parent's mtime/ctime/nlink, the child's
  // nlink/ctime) unknown, in one transaction.
  ASSIGN_OR_RETURN(Mutation mutation,
                   BeginRemove(ctx_, parent, name, child.id));
  // The kernel will keep asking about the child if something still refers
  // to it (a working directory, an O_PATH descriptor); once removed, it is
  // reachable only through a descriptor taken now.
  std::optional<FileDescriptor> held = HoldForRemoval(request, child.id);

  // Phase 2: the backing unlinkat (RemoveName). On failure (ENOTEMPTY, EBUSY,
  // ...) the error is returned as is, after a best-effort re-resolve (see
  // ReresolveAfterFailure).
  ctx_.events->MutationSyscallStarting(ctx_);
  absl::Status unlinked = RemoveName(request, mutation, caller, parent, name,
                                     child.id, is_dir, before, held);
  AskForNameOfClient(parent, std::to_array({child.id}));
  // Model: UnlinkSyscall.
  MutationReturned(mutation, unlinked, /*journaled=*/true);
  if (!unlinked.ok()) {
    mutation.End();
    absl::Status answer = AnswerToFailedChange(
        request, std::move(unlinked),
        {{.directory = parent, .name = name, .is = child}});
    ReresolveAfterFailure(request, parent, names);
    RefreshAfterFailure(request, std::to_array({parent}));
    return answer;
  }
  NamesChanged({parent, child.id});

  // Phase 3, one transaction (row F1513; see Removal). The unlink has
  // happened: from here on each failure is logged and leaves what it did
  // not record unknown, never replied (audit-races F7). The reads first,
  // with the mutation in flight: the parent's statx (the model's U_dstat),
  // then what the child's row becomes. Then the name absent, the parent's
  // attributes and the child's fate, each only if no other mutation of its
  // object overlapped this one (Mutation::Owns; else it stays unknown).
  constexpr std::string_view kOp = "Unlink/Rmdir";
  std::vector<AttrsRead> reads;
  ReadAttrs(request, parent, std::nullopt, kOp, reads);
  bool was_held = held.has_value();
  Removal removal{.id = child.id, .held = std::move(held)};
  ReadRemoval(request, removal, parent, is_dir, kOp);
  AnswerMark mark(ctx_.answers, child.id);
  absl::Status recorded = ctx_.db.Transaction([&]() -> absl::Status {
    if (mutation.Owns(parent)) {
      RETURN_IF_ERROR(Phase3Step(
          ctx_, kOp, [&] { return SetNegative(ctx_, parent, name); }));
    }
    RETURN_IF_ERROR(RecordAttrs(mutation, reads, kOp));
    return RecordRemoval(mutation, removal, kOp);
  });
  LogPhase3Failure(kOp, recorded);
  mutation.End();
  SettleRemoval(std::move(mark), request, removal, recorded.ok());
  NoteRemoved(request, child.id, was_held);
  // The kernel marks the parent's modify fields stale without moving its
  // attr_version (fs/fuse/dir.c: fuse_unlink, fuse_dir_changed, Linux
  // v7.3-rc7): both dropped, after phase 3 (formal/kcache.tla's
  // drop_after_change).
  // Read, not pinned: nothing rests on it
  DropKernelAttrs(std::to_array({parent, child.id}), kOp);
  return req.ReplyErrno(0);
}

absl::Status DirCacheFS::Symlink(Request &request, FuseRequest &req,
                                 std::string_view link, InodeId parent,
                                 std::string_view name) {
  if (IsStub(parent)) return RefuseStub(req, parent, "symlink");
  ASSIGN_OR_RETURN(Credentials caller, CallerTheKernelJudged(req));
  ASSIGN_OR_RETURN(
      NewChild child,
      CreateChild(
          request, parent, name,
          DiskRef<absl::StatusOr<NameWas>(const Mutation &,
                                          const FileDescriptor &)>(
              [&](const Mutation &mutation, const FileDescriptor &parent_fd)
                  ABSL_EXCLUSIVE_LOCKS_REQUIRED(
                      kMayWaitForDisk) -> absl::StatusOr<NameWas> {
                    RETURN_IF_ERROR(SymlinkAt(ctx_, request, mutation, caller,
                                              parent_fd, name, link));
                    return NameWas::kAbsent;
                  }),
          &req));
  // The object exists: a refresh that fails falls back to its probe's
  // attributes rather than failing the create, and a reply that still
  // cannot be made is EEXIST (CreatedButNotCompleted).
  absl::StatusOr<EntryReply> entry =
      EntryAfterPhase2(request, child.id, /*fetched=*/{}, child.stx);
  if (!entry.ok()) {
    return CreatedButNotCompleted(parent, name, entry.status());
  }
  return ReplyEntry(request, req, *entry);
}

namespace {

// Phase 3 of a rename for its old name, `name` in `parent`, which holds
// `old_name` after; `dst` is the object the new name held.
absl::Status RecordOldName(Context &ctx, std::string_view op, InodeId parent,
                           std::string_view name, RenamePlan::OldName old_name,
                           InodeId dst) {
  if (old_name == RenamePlan::OldName::kNothing) {
    return Phase3Step(ctx, op, [&] { return SetNegative(ctx, parent, name); });
  }
  if (old_name == RenamePlan::OldName::kDestination) {
    return Phase3Step(ctx, op,
                      [&] { return LinkDentry(ctx, parent, name, dst); });
  }
  // It stays unknown, as phase 1 left it (the model's WhiteoutEntry).
  return absl::OkStatus();
}

// The names that `src` and an exchanged `dst` were opened by moved with them.
void NoteRenamed(Context &ctx, InodeId src, InodeId dst, const RenamePlan &plan,
                 const NameInDirectory &from, const NameInDirectory &to) {
  if (!ctx.hidden_files.has_value() || plan.does_nothing) return;
  ctx.hidden_files->Renamed(src, from, to);
  if (plan.old_name == RenamePlan::OldName::kDestination) {
    ctx.hidden_files->Renamed(dst, to, from);
  }
}

// NoteNamedInLateDirectory of each object that a rename moves.
absl::Status NoteMovedToLateDirectory(Context &ctx, InodeId parent,
                                      InodeId newparent, InodeId src,
                                      const RenamePlan &plan) {
  RETURN_IF_ERROR(NoteNamedInLateDirectory(ctx, newparent, src));
  if (!plan.displaced.has_value() || plan.replaced) return absl::OkStatus();
  return NoteNamedInLateDirectory(ctx, parent, *plan.displaced);
}

}  // namespace

std::vector<InodeId> DirCacheFS::MovedAcross(InodeId parent, InodeId newparent,
                                             InodeId src,
                                             const RenamePlan &plan) const {
  const MountpointNames &mountpoints = ctx_.mountpoints;
  // (With both below too: what is not known of one may be that it is not.)
  if (parent == newparent ||
      (!mountpoints.Below(parent) && !mountpoints.Below(newparent))) {
    return {};
  }
  std::vector<InodeId> moved = {src};
  if (plan.displaced.has_value() && !plan.replaced) {
    moved.push_back(*plan.displaced);
  }
  return moved;
}

absl::StatusOr<bool> DirCacheFS::TakesDirectoryAcross(Request &request,
                                                      InodeId parent,
                                                      InodeId newparent,
                                                      InodeId src,
                                                      const RenamePlan &plan) {
  MountpointNames &mountpoints = ctx_.mountpoints;
  if (!mountpoints.Guarded() || parent == newparent) return false;
  ASSIGN_OR_RETURN(CachedAttr moved, RequireAttr(src));
  bool directory = S_ISDIR(moved.st.st_mode);
  if (plan.displaced.has_value() && !plan.replaced) {
    ASSIGN_OR_RETURN(CachedAttr exchanged, RequireAttr(*plan.displaced));
    directory = directory || S_ISDIR(exchanged.st.st_mode);
  }
  if (!directory) return false;
  for (InodeId dir : {parent, newparent}) {
    // A look at it failed: now it must be known.
    if (!mountpoints.unsettled.contains(dir)) continue;
    RETURN_IF_ERROR(LookAtSide(ctx_, request, dir));
  }
  return mountpoints.Below(parent) != mountpoints.Below(newparent);
}

void DirCacheFS::RecordRename(Request &request, const RenameCall &rename,
                              const RenamePlan &plan,
                              std::optional<FileDescriptor> held_dst,
                              Mutation &mutation) {
  // The rename has happened: from here on each failure is logged and
  // leaves what it did not record unknown, never replied (audit-races F7).
  // Phase 3, one transaction (row F1513; see Removal): the reads first,
  // with the mutation in flight (both parents' statx, the model's R_dstat
  // and R_estat; src's; an exchanged dst's; a replaced dst's fate), then
  // the dentries as they now are and what was read, each under Owns of its
  // object. A moved directory's cached subtree hangs off its unchanged id.
  // src and dst are what the names held when renameat2 ran (the kernel's
  // lock: Rename), whatever other links the objects have.
  constexpr std::string_view kOp = "Rename";
  std::vector<AttrsRead> reads;
  for (InodeId id : plan.read_again.Span()) {
    ReadAttrs(request, id, std::nullopt, kOp, reads);
  }
  bool dst_was_held = held_dst.has_value();
  Removal removal{.id = rename.dst, .held = std::move(held_dst)};
  if (plan.replaced) {
    // As in Unlink: a replaced directory can only have been empty, and is
    // gone for good, but where native programs change names too.
    if (absl::StatusOr<CachedAttr> dst_attr = RequireAttr(rename.dst);
        !dst_attr.ok()) {
      LogPhase3Failure(kOp, dst_attr.status());
    } else {
      ReadRemoval(request, removal, rename.newparent,
                  S_ISDIR(dst_attr->st.st_mode), kOp);
    }
  }
  InodeId replaced[] = {rename.dst};
  AnswerMark mark(ctx_.answers,
                  std::span(replaced).first(plan.replaced ? 1 : 0));
  absl::Status recorded = ctx_.db.Transaction([&]() -> absl::Status {
    if (mutation.Owns(rename.newparent)) {
      RETURN_IF_ERROR(Phase3Step(ctx_, kOp, [&] {
        return LinkDentry(ctx_, rename.newparent, rename.newname, rename.src);
      }));
    }
    if (mutation.Owns(rename.parent)) {
      RETURN_IF_ERROR(RecordOldName(ctx_, kOp, rename.parent, rename.name,
                                    plan.old_name, rename.dst));
    }
    RETURN_IF_ERROR(RecordAttrs(mutation, reads, kOp));
    return RecordRemoval(mutation, removal, kOp);
  });
  LogPhase3Failure(kOp, recorded);
  mutation.End();
  SettleRemoval(std::move(mark), request, removal, recorded.ok());
  if (plan.replaced) {
    NoteRemoved(request, rename.dst, dst_was_held);
  }
}

void DirCacheFS::RecordCrossing(Request &request, const RenameCall &rename,
                                const RenamePlan &plan,
                                std::optional<FileDescriptor> held_dst,
                                Mutation &mutation) {
  constexpr std::string_view kOp = "Rename across a mountpoint";
  std::optional<InodeId> outer;
  std::string_view outer_name;
  for (auto [dir, name] : {std::pair(rename.parent, rename.name),
                           std::pair(rename.newparent, rename.newname)}) {
    if (ctx_.mountpoints.Below(dir)) continue;
    outer = dir;
    outer_name = name;
  }
  std::vector<AttrsRead> reads;
  if (outer.has_value()) ReadAttrs(request, *outer, std::nullopt, kOp, reads);
  LogPhase3Failure(kOp, ctx_.db.Transaction(
                            [&] { return RecordAttrs(mutation, reads, kOp); }));
  mutation.End();
  // What the name outside holds now: a native program may have changed what the
  // call moved, or what it moved since. As the next request would, while the
  // disk is awake (formal/names_below.tla, LookupF); else it stays unknown.
  InodeId found = 0;
  if (outer.has_value()) {
    absl::StatusOr<LookupResult> looked =
        LookupOrPopulate(ctx_, request, *outer, outer_name);
    LogPhase3Failure(kOp, looked.status());
    if (looked.ok()) found = looked->id;
  }
  // A replaced object that its name still has was not: both names were its.
  if (!plan.replaced || found == rename.dst) return;
  RecordReplaced(request, rename.dst, rename.newparent, std::move(held_dst),
                 kOp, mutation);
}

void DirCacheFS::RecordReplaced(Request &request, InodeId id, InodeId parent,
                                std::optional<FileDescriptor> held,
                                std::string_view op, const Mutation &ended) {
  bool was_held = held.has_value();
  Removal removal{.id = id, .held = std::move(held)};
  absl::StatusOr<CachedAttr> row = RequireAttr(id);
  if (!row.ok()) {
    LogPhase3Failure(op, row.status());
    SettleRemoval(AnswerMark(ctx_.answers, id), request, removal,
                  /*recorded=*/false);
    return;
  }
  // Not read, it records nothing: the row's count may be from after the rename
  // already (RecordCrossing's look-up may find another link of the file), or a
  // native program may have made another name of the file
  // below. The attributes stay unknown, and a leftover row is harmless.
  ReadRemoved(request, removal, parent, S_ISDIR(row->st.st_mode), op,
              std::numeric_limits<uint32_t>::max());
  AnswerMark mark(ctx_.answers, id);
  absl::Status recorded =
      ctx_.db.Transaction([&] { return RecordRemoval(ended, removal, op); });
  LogPhase3Failure(op, recorded);
  SettleRemoval(std::move(mark), request, removal, recorded.ok());
  NoteRemoved(request, id, was_held);
  // One that has other links, or is open: `ended` records nothing more.
  if (removal.fate == Removal::Fate::kAttrs) {
    NoteBestEffort("refresh after a rename", RefreshAttrsOf(request, id));
  }
}

absl::Status DirCacheFS::Rename(Request &request, FuseRequest &req,
                                InodeId parent, std::string_view name,
                                InodeId newparent, std::string_view newname,
                                unsigned int flags) {
  // The kernel's own check (fs/namei.c:6288-6293, Linux v7.3-rc7,
  // filename_renameat2; fs/fuse/dir.c:1319-1320, fuse_rename2).
  // Pinned: NameCallsFactsTest.EachCallDoesWhatItsStandInDoes
  if (!RenameTakesFlags(flags)) return req.ReplyErrno(EINVAL);
  // Out of or into a stub: across the boundary.
  if (IsStub(parent)) return RefuseStub(req, parent, "rename", EXDEV);
  if (IsStub(newparent)) {
    return RefuseStub(req, newparent, "rename", EXDEV);
  }

  RETURN_IF_ERROR(
      PrepareNames(request, {{parent, name}, {newparent, newname}}));
  ASSIGN_OR_RETURN(Credentials caller, CallerTheKernelJudged(req));

  // Resolve the source and the destination, then phase 1: phase 3 links
  // the names to these ids, and Mutation::Owns only notices overlaps from
  // phase 1 on. They are what the names hold when renameat2 runs: only a
  // change of a parent's entries changes that, and every one takes the
  // parent's lock, which the kernel holds for both parents from before it
  // sent this request until the reply (Linux v7.3-rc7 fs/namei.c:
  // __start_renaming's lock_rename). Phase 1 refuses nothing (the invariant
  // checker's no-phase-1-refusal; formal/ finding rename_stale_source is
  // what a change of the entries would do).
  // Pinned: FuseDirectoryLockFactsTest.NoOtherChangeIsSentBeforeTheReply
  ASSIGN_OR_RETURN(LookupResult src,
                   LookupOrPopulate(ctx_, request, parent, name));
  // Model: RenameResolveDst.
  ctx_.events->NameResolved(ctx_, parent, name,
                            src.kind != LookupResult::Kind::kNegative);
  if (src.kind == LookupResult::Kind::kNegative) {
    return req.ReplyErrno(ENOENT);
  }
  // The stub itself, moved or replaced: across the boundary.
  if (src.kind == LookupResult::Kind::kRefused) {
    return RefuseStub(req, src.id, "rename", EXDEV);
  }
  RET_CHECK_EQ(src.kind, LookupResult::Kind::kFound);
  // The destination is resolved (populating newparent if need be) rather
  // than merely looked up: if the rename replaces an existing object, its
  // row -- which may be cached through another hard link, or an NFS
  // handle, even when this name is not -- must learn its new link count
  // (or be deleted) in phase 3, and that needs its id.
  ASSIGN_OR_RETURN(LookupResult dst,
                   LookupOrPopulate(ctx_, request, newparent, newname));
  RET_CHECK_NE(dst.kind, LookupResult::Kind::kUnknown);
  if (dst.kind == LookupResult::Kind::kRefused) {
    return RefuseStub(req, dst.id, "rename", EXDEV);
  }
  // (Two links to one inode: the kernel's vfs_rename() treats this as a
  // successful no-op and never sends it, but one may arrive, e.g. through a
  // stale kernel dentry.)
  std::optional<RenamePlan> plan = PlanRename(
      {.parent = parent,
       .newparent = newparent,
       .src = src.id,
       .dst = dst.kind == LookupResult::Kind::kFound ? std::optional(dst.id)
                                                     : std::nullopt},
      flags);
  if (!plan.has_value()) return req.ReplyErrno(ENOENT);
  ASSIGN_OR_RETURN(
      bool refused,
      TakesDirectoryAcross(request, parent, newparent, src.id, *plan));
  if (refused) return req.ReplyErrno(EXDEV);
  std::vector<std::string> names = {std::string(name)};
  std::vector<std::string> newnames = {std::string(newname)};

  std::optional<FileLosingName> dst_before = BeforeRemoval(newparent, dst.id);

  // Phase 1, one transaction: mark both names unknown, and every attribute
  // set the plan says the rename changes.
  std::vector<InodeId> crossing = MovedAcross(parent, newparent, src.id, *plan);
  RETURN_IF_ERROR(
      NoteMovedToLateDirectory(ctx_, parent, newparent, src.id, *plan));
  ASSIGN_OR_RETURN(Mutation mutation, BeginRename(ctx_, parent, name, newparent,
                                                  newname, *plan, crossing));
  // Before the call: a native program sees the new name before the kernel has
  // the reply (formal/names_below.tla, Begin;
  // known_bugs/names_below_move_kept).
  DropKernelAttrs(crossing, "Rename");

  // A replaced dst is removed as an unlink would remove it (see
  // RemoveChild).
  std::optional<FileDescriptor> held_dst;
  if (plan->replaced) held_dst = HoldForRemoval(request, dst.id);

  // Phase 2: the backing renameat2. On failure (EXDEV, ENOTEMPTY, EEXIST
  // for RENAME_NOREPLACE, ...) the error is returned unchanged, after a
  // best-effort re-resolve (see ReresolveAfterFailure).
  ctx_.events->MutationSyscallStarting(ctx_);
  absl::Status renamed = RenameName(request, mutation, caller,
                                    {.parent = parent,
                                     .name = name,
                                     .newparent = newparent,
                                     .newname = newname},
                                    flags, *plan, dst_before, held_dst);
  // Model: RenameSyscall.
  MutationReturned(mutation, renamed, /*journaled=*/!plan->does_nothing);
  if (!renamed.ok()) {
    mutation.End();
    absl::Status answer = AnswerToFailedChange(
        request, std::move(renamed),
        {{.directory = parent, .name = name, .is = src},
         {.directory = newparent, .name = newname, .is = dst}});
    ReresolveAfterFailure(request, parent, names);
    ReresolveAfterFailure(request, newparent, newnames);
    RefreshAfterFailure(request, std::to_array({parent, newparent}));
    return answer;
  }
  // And that of a directory that was replaced goes with it.
  NamesChanged({parent, newparent, dst.id});

  RenameCall call = {.parent = parent,
                     .name = name,
                     .newparent = newparent,
                     .newname = newname,
                     .src = src.id,
                     .dst = dst.id};
  if (crossing.empty()) {
    RecordRename(request, call, *plan, std::move(held_dst), mutation);
  } else {
    RecordCrossing(request, call, *plan, std::move(held_dst), mutation);
  }
  NoteRenamed(ctx_, src.id, dst.id, *plan,
              {.directory = parent, .name = names.front()},
              {.directory = newparent, .name = newnames.front()});
  // The kernel marks the parents' and the moved objects' fields stale
  // without moving their attr_version (fs/fuse/dir.c: fuse_rename_common,
  // fuse_dir_changed, fuse_update_ctime, Linux v7.3-rc7): every inode the
  // rename changed is dropped, after phase 3 (formal/kcache.tla's
  // drop_after_change).
  // Read, not pinned: nothing rests on it
  DropKernelAttrs(plan->changed.Span(), "Rename");
  return req.ReplyErrno(0);
}

void DirCacheFS::ReresolveAfterFailure(Request &request, InodeId parent,
                                       std::span<const std::string> names) {
  // Phase 1 left `names` unknown, which is safe but not free: e.g. a
  // directory whose own dentry is unknown has no cached parent, so its ".."
  // costs a trip to the backing filesystem (ParentOf) until the
  // name is resolved. Re-reading just these names from the backing
  // filesystem now (one probe each, ResolveName; not assuming the
  // failed syscall changed nothing) restores that. Best effort: the op's
  // own error is what gets replied, whatever happens here.
  for (const std::string &name : names) {
    NoteBestEffort("resolving a name after a failure",
                   ReresolveName(request, parent, name).status());
  }
}

absl::Status DirCacheFS::AnswerToFailedChange(
    Request &request, absl::Status failed,
    std::initializer_list<KernelEntry> entries) {
  if (!ctx_.hidden_files.has_value()) return failed;
  absl::Status answer = failed;
  for (const KernelEntry &entry : entries) {
    absl::StatusOr<bool> as_before =
        ServerHasAsBefore(ctx_, request, entry.directory, entry.name, entry.is);
    LogIfFailed(as_before, "whether a change of names that failed was made");
    if (as_before.value_or(false)) continue;
    LOG(WARNING) << "a change of " << EscapeBytes(entry.name)
                 << " in directory " << entry.directory
                 << " failed, and it was made or that is not known: " << failed;
    NamesChanged({entry.directory});
    DropKernelAttrs(std::to_array({entry.directory}),
                    "a failed change of names");
    answer = ErrnoToStatus(EINTR, "A change that may have been made failed");
  }
  return answer;
}

absl::Status DirCacheFS::LinkRemoved(Request &request, FuseRequest &req,
                                     InodeId src, InodeId newparent,
                                     std::string_view newname) {
  RETURN_IF_ERROR(PrepareNames(request, {{newparent, newname}}));
  auto removed = removed_.Find(src);
  RET_CHECK(removed != removed_.end()) << "LinkRemoved of inode " << src;
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
  const FileDescriptor &fd = *removed->second.fd;
  // Phase 1 as for a create of `newname` (BeginCreate: the name and
  // newparent's attributes unknown, newparent dirty): if the link happens,
  // the name holds an object the cache has no row for.
  ASSIGN_OR_RETURN(Mutation mutation, BeginCreate(ctx_, newparent, newname));
  // The linked object has no row, so BeginCreate does not name it: a
  // Mutation of `src` that only moves the guards, held over the link. It ends
  // before phase 3, whose fill of `src` begins after the link.
  InodeId of_src[] = {src};
  Mutation guards_of_src = BeginGuardsOnly(ctx_, of_src);
  // Phase 2. The backing filesystem's answer is the reply: vfs_link refuses
  // an inode with no link left (ENOENT) unless O_TMPFILE made it linkable
  // (an O_TMPFILE file without O_EXCL that was closed unnamed while the
  // kernel still held it, which RetireRemoved made a removed object: that
  // link succeeds), and refuses a directory (EPERM).
  ctx_.events->MutationSyscallStarting(ctx_);
  absl::Status linked =
      LinkFd(ctx_, request, mutation, caller, fd, newparent, newname);
  guards_of_src.End();
  MutationReturned(mutation, linked, /*journaled=*/true);
  if (!linked.ok()) {
    mutation.End();
    // The linked object's too, which the mutation does not name (no row).
    DropKernelAttrs(std::to_array({src}), "Link");
    return AnswerToFailedMake(request, &req, newparent, newname,
                              std::move(linked));
  }
  NamesChanged({newparent});
  // Phase 3, one transaction (row F1513): the object's row back under its
  // nodeid, the name linked to it, the row dirty, newparent's attributes
  // (RecordRelinked). The link exists: from here on a
  // failure is logged, never replied (audit-races F7), save one interim
  // exception (row F1358, below: a row with no times whose RecordRelinked
  // failed), and there is no interruption point.
  CachedAttr row = removed->second.row;
  // Until the record goes, or is noted named: the record answers for the
  // nodeid from the object itself, also once the row is back beside it
  // (SettleEachReinstated), so over the calls on the source in here too.
  std::optional<AnswerMark> begun(std::in_place, ctx_.answers, src);
  absl::StatusOr<struct statx> relinked =
      RecordRelinked(ctx_, request, mutation, *begun, src, row.fuse_gen, fd,
                     newparent, newname);
  mutation.End();
  // The object has a row again (or, if recording it failed, none: the
  // record still answers for it until the last FORGET). Settled here, at
  // once, while `removed` is valid: ReinstateInode noted the reinstatement,
  // which the settle at the request's end then finds settled already.
  if (relinked.ok()) {
    NoteRowBack(*begun, request, src, removed->second);
    removed_.Erase(*begun, src);
  } else {
    // The object has a name the cache does not know, and no row: a resolve
    // of the name, or else the record's last FORGET, gives the nodeid its
    // row back (row F1632; RemovedFile::named).
    removed->second.named = true;
  }
  begun.reset();
  // As Link's.
  DropKernelAttrs(std::to_array({newparent}), "Link");
  // What the relink's statx read (its probe), or the row's last known
  // attributes when it read nothing usable: a failed RecordRelinked answers
  // from the row with no timeout, rather than failing a link that happened. A
  // statx time that is no time is replied as reported, with no timeout. A
  // row with no times (inserted from a statx whose times were not times)
  // has nothing to reply when RecordRelinked failed (its statx, its read of
  // newparent's row, its probe or its transaction): for now the link is
  // replied as not completed (LinkNotCompleted's EEXIST, with that error in
  // its log line), never with a stand-in time. That is interim: row F1358
  // replies the raw times, uncached (design.md, runtime invariant checks).
  if (!relinked.ok() && !row.times.has_value()) {
    return LinkNotCompleted(src, newparent, newname, relinked.status());
  }
  LogUncachedReply("Link", relinked.status());
  ReplyAttr adopted = relinked.ok() ? WithStatxLogged(src, row, *relinked)
                                    : ReplyAttr{.attr = row};
  EntryReply entry{};
  entry.nodeid = static_cast<uint64_t>(src);
  entry.generation = row.fuse_gen;
  absl::StatusOr<struct stat> st = StatOf(adopted);
  if (!st.ok()) return LinkNotCompleted(src, newparent, newname, st.status());
  entry.attr = *st;
  entry.attr_timeout = ReplyTimeoutFor(request, src, adopted);
  entry.entry_timeout = kKernelCacheTimeout;
  return ReplyEntry(request, req, entry);
}

absl::Status DirCacheFS::LinkNotCompleted(InodeId src, InodeId newparent,
                                          std::string_view newname,
                                          const absl::Status &why) const {
  // The link exists but no entry can be replied for it. An error reply
  // leaves the kernel's cached attributes of src (its link count and ctime)
  // and its negative entry of newname (fs/fuse/dir.c: fuse_link,
  // create_new_entry, Linux v7.3-rc7), except that EEXIST drops the entry:
  // so src's attributes are dropped and the reply is EEXIST, as a create's
  // is (CreatedButNotCompleted; formal/kcache.tla's error_paths).
  // Pinned: FuseAbsentNameFactsTest.EexistMakesTheKernelAskAgainAndEnospcDoesNot
  DropKernelAttrs(std::to_array({src}), "Link");
  return CreatedButNotCompleted(newparent, newname, why);
}

absl::Status DirCacheFS::Link(Request &request, FuseRequest &req, InodeId src,
                              InodeId newparent, std::string_view newname) {
  // A stub, or into one: across the boundary (the kernel links no
  // directory anyway, so only a forged request gets here).
  if (IsStub(src)) return RefuseStub(req, src, "link", EXDEV);
  if (IsStub(newparent)) {
    return RefuseStub(req, newparent, "link", EXDEV);
  }
  RETURN_IF_ERROR(RequireAttr(newparent).status());
  // The linkat has CAP_DAC_OVERRIDE (LinkFd), which a server knows nothing of.
  RETURN_IF_ERROR(AskAsCaller(request, req, newparent, W_OK | X_OK));
  if (auto removed = removed_.Find(src); removed != removed_.end()) {
    return LinkRemoved(request, req, src, newparent, newname);
  }

  // Missing row -> ESTALE, as above; see RequireAttr().
  RETURN_IF_ERROR(RequireAttr(src).status());
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
  RETURN_IF_ERROR(PrepareNames(request, {{newparent, newname}}));

  // Phase 1: mark (newparent, newname) unknown, and the attributes the
  // link changes (src's nlink/ctime, newparent's mtime/ctime/size).
  std::vector<InodeId> crossing;
  if (ctx_.mountpoints.Below(newparent)) crossing.push_back(src);
  RETURN_IF_ERROR(NoteNamedInLateDirectory(ctx_, newparent, src));
  ASSIGN_OR_RETURN(Mutation mutation,
                   BeginLink(ctx_, src, newparent, newname, crossing));
  // Before the call, as in Rename.
  DropKernelAttrs(crossing, "Link");

  // Phase 2: the backing linkat. On failure (EEXIST, EXDEV, ...)
  // (newparent, newname) is re-resolved from the backing filesystem, as
  // CreateChild does, before the error is replied (AnswerToFailedMake).
  ctx_.events->MutationSyscallStarting(ctx_);
  absl::Status linked =
      LinkAt(ctx_, request, mutation, caller, src, newparent, newname);
  MutationReturned(mutation, linked, /*journaled=*/true);
  if (!linked.ok()) {
    mutation.End();
    return AnswerToFailedMake(request, &req, newparent, newname,
                              std::move(linked), src);
  }
  NamesChanged({newparent});

  // Phase 3, one transaction (row F1513): the new dentry, the bumped nlink
  // and newparent's attributes (its mtime and ctime, and on some
  // filesystems its size), read first with the mutation in flight
  // (RecordNewLink). The link exists: failures from here on are logged,
  // never replied (audit-races F7), a phase 3 that fails whole included
  // (the reply is the linked file's entry: the model's CRecFailedReply),
  // save one interim exception (row F1358): when no read of src's
  // attributes succeeds and its row has no times, EntryAfterPhase2 fails,
  // and the link is replied as not completed (LinkNotCompleted). An unnamed
  // file (Tmpfile) has its first name now.
  tmpfiles_.erase(src);
  // Linked, so not removed (an O_TMPFILE file whose row's delete was refused).
  deletes_.Drop(src);
  LogPhase3Failure(
      "Link",
      RecordNewLink(ctx_, request, mutation, src, newparent, newname).status());
  mutation.End();
  // The kernel marks newparent's modify fields stale without moving its
  // attr_version (fs/fuse/dir.c: create_new_entry, fuse_dir_changed, Linux
  // v7.3-rc7): dropped, after phase 3 (formal/kcache.tla's
  // drop_after_change). src's come in the reply, whose install moves its
  // attr_version.
  // Pinned: FuseInvalInodeFactsTest.AnOlderReplyIsNotKept
  DropKernelAttrs(std::to_array({newparent}), "Link");

  absl::StatusOr<EntryReply> entry = EntryAfterPhase2(request, src);
  if (!entry.ok()) {
    return LinkNotCompleted(src, newparent, newname, entry.status());
  }
  return ReplyEntry(request, req, *entry);
}

void DirCacheFS::NoteRemoved(Request &request, InodeId id, bool was_held) {
  SettleReinstated(request);
  NoteLifetime(id, LifetimeStep::kRemoved, was_held ? 1 : 0);
}

}  // namespace dcfs
