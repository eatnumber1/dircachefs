// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The requests that read one object: GETATTR, READLINK, GETXATTR, LISTXATTR,
// STATFS and ACCESS.

#include <fcntl.h>
#include <linux/capability.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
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
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/dir_cache_fs_internal.h"
#include "dcfs/disk_wait.h"
#include "dcfs/fuse_request.h"
#include "dcfs/inline_io.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/nfs4_acl.h"
#include "dcfs/open_files.h"
#include "dcfs/protocol_events.h"
#include "dcfs/removed_files.h"
#include "fusewire/fuse_wire.h"
#include "ringwork/co.h"
#include "ringwork/status_macros.h"

namespace dcfs {

namespace {

// Both ACLs' names begin so.
constexpr std::string_view kAclXattrPrefix = "system.posix_acl_";

}  // namespace

std::optional<EntryReply> DirCacheFS::AttrsFromCache(Request &request,
                                                     InodeId id) const {
  // A removed object has no row, unless a resolve gave it one back, and then
  // OwesNothingFor says no until SettleReinstated has ended its record.
  absl::StatusOr<CachedAttr> row = GetAttr(ctx_, id);
  // No error is lost here: whoever serves the whole request asks all this
  // again, and answers what fails then. (A stub has no such row.)
  if (!row.ok() || !row->valid) return std::nullopt;
  absl::StatusOr<EntryReply> entry =
      EntryOf(request, id, ReplyAttr{.attr = *row});
  return entry.ok() ? std::optional(*entry) : std::nullopt;
}

absl::Status DirCacheFS::ReplyAttrsFromCache(FuseRequest &req,
                                             const EntryReply &entry) {
  auto id = static_cast<InodeId>(entry.nodeid);
  {
    // Model: a getattr's first step (GAFrom), served, as in FreshAttr.
    Scope scope(*ctx_.events, ctx_, &ProtocolEvents::GetattrBegin,
                &ProtocolEvents::GetattrEnd, id, true);
  }
  absl::Cleanup settle = [&] { SettlePlaceholder(id); };
  return req.ReplyAttr(entry.attr, entry.attr_timeout);
}

absl::Status DirCacheFS::Getattr(Request &request, FuseRequest &req,
                                 InodeId id) {
  if (removed_.Contains(id)) {
    ASSIGN_OR_RETURN(ReplyAttr reply, RequireAttrOrRemoved(request, id));
    ASSIGN_OR_RETURN(struct stat st, StatOf(reply));
    return req.ReplyAttr(st, ReplyTimeoutFor(request, id, reply));
  }
  // A placeholder made for a nodeid the kernel holds no counted lookup of
  // goes again (a pin stays).
  absl::Cleanup settle = [&] { SettlePlaceholder(id); };
  ASSIGN_OR_RETURN(EntryReply entry, EntryFor(request, id));
  return req.ReplyAttr(entry.attr, entry.attr_timeout);
}

co::Co<absl::StatusOr<std::string>> DirCacheFS::ReadTarget(Request &request,
                                                           InodeId id) {
  if (!removed_.Contains(id)) {
    absl::StatusOr<std::string> read = co_await ReadTargetByRow(request, id);
    // One that was removed meanwhile, with its row, is read as one that was
    // before, whatever the handle gave. That moves its access time too.
    if (!removed_.Contains(id)) {
      // That read of the source moved no access time (AskSymlink).
      if (read.ok()) StampAtime(request, id);
      co_return read;
    }
  }
  co_return co_await ReadSymlinkFd(ctx_, request,
                                   *removed_.Find(id)->second.fd);
}

co::Co<absl::StatusOr<std::string>> DirCacheFS::ReadTargetByRow(
    Request &request, InodeId id) {
  // Confirm this really is a symlink (rather than, say, a caller racing a
  // stale nodeid) before reading the backing filesystem.
  CO_ASSIGN_OR_RETURN(CachedAttr row, RequireAttr(id));
  ReplyAttr reply = {.attr = row};
  if (!row.valid) {
    CO_ASSIGN_OR_RETURN(reply, co_await ReadAttr(request, id, reply));
  }
  if (!S_ISLNK(reply.attr.st.st_mode)) {
    co_return absl::InternalError(
        absl::StrCat("Readlink on non-symlink inode ", id));
  }

  CacheFill snapshot = BeginFill(ctx_);
  CO_ASSIGN_OR_RETURN(SymlinkQuestion question,
                      BeginReadSymlink(ctx_, request, id));
  SymlinkAnswer answer = co_await AskSymlink(ctx_, question);
  absl::StatusOr<std::string> read =
      EndReadSymlink(ctx_, request, std::move(question), std::move(answer));
  CO_ASSIGN_OR_RETURN(std::string target, std::move(read));
  AnswerUnrecorded(ctx_, id, "symlink target",
                   FillSymlink(ctx_, snapshot, id, target).status());
  co_return target;
}

absl::Status DirCacheFS::Readlink(Request &request, FuseRequest &req,
                                  InodeId id) {
  if (IsStub(id)) return RefuseStub(req, id, "readlink");
  // What the cache has is answered without a coroutine, whose frame costs an
  // allocation.
  if (!removed_.Contains(id)) {
    absl::StatusOr<std::string> cached = CachedReadlink(ctx_, id);
    if (cached.ok()) {
      // Served from the cache: the access time is stamped there.
      StampAtime(request, id);
      return req.ReplyReadlink(*cached);
    }
    if (!absl::IsNotFound(cached.status())) return cached.status();
  }
  InlineIo io;
  co::Request<absl::StatusOr<std::string>> run(io, ReadTarget(request, id));
  ASSIGN_OR_RETURN(std::string target, AnswerAtOnce(io, run));
  return req.ReplyReadlink(target);
}

absl::Status DirCacheFS::Statfs(Request &request, FuseRequest &req,
                                InodeId id) {
  // A stale nodeid is ESTALE; every other, a removed object's and a stub's
  // too, is on the source filesystem.
  RETURN_IF_ERROR(RequireAttrOrRemoved(request, id).status());
  InlineIo io;
  co::Request<absl::StatusOr<struct statvfs>> run(
      io, StatFilesystem(ctx_, request));
  ASSIGN_OR_RETURN(struct statvfs st, AnswerAtOnce(io, run));
  return req.ReplyStatfs(st);
}

namespace {

// The reply to a getxattr(2) or listxattr(2) that offered `size` bytes, for
// an answer of `length` bytes: its length (size 0), ERANGE if it does not fit
// (a cached answer: the backing was not asked, so the room is checked here),
// or the bytes.
absl::Status ReplyXattr(FuseRequest &req, size_t size, size_t length,
                        std::string_view bytes) {
  if (size == 0) return req.ReplyXattrSize(length);
  if (size < length) return req.ReplyErrno(ERANGE);
  return req.ReplyBuf(bytes);
}

// Whether xattr `name` is one that reading it needs the right to read the
// object (fs/xattr.c:xattr_permission).
// Pinned: BackingCallsFactsTest.OnlyAUsersXattrNeedsTheRightToReadTheObject
bool IsUserXattr(std::string_view name) { return name.starts_with("user."); }

}  // namespace

absl::Status DirCacheFS::ReplyAcl(Request &request, FuseRequest &req,
                                  InodeId id, size_t size, mode_t mode) {
  ASSIGN_OR_RETURN(std::string acl, AclOf(request, id));
  if (ModeSaysAll(acl, mode)) return req.ReplyErrno(ENODATA);
  return ReplyXattr(req, size, acl.size(), acl);
}

absl::Status DirCacheFS::ReplyDerivedXattr(Request &request, FuseRequest &req,
                                           InodeId id, std::string_view name,
                                           size_t size) {
  // The cache says nothing of these (XattrsOf in backing.cc).
  auto it = removed_.Find(id);
  ASSIGN_OR_RETURN(Credentials caller, CallerTheKernelJudged(req));
  HeldFd open = OpenFdOf(id);
  InlineIo io;
  co::Request<absl::StatusOr<XattrBytes>> run(
      io, ReadDerivedXattr(
              ctx_, request, caller, id, name, size,
              it != removed_.end()
                  ? absl::optional_ref<const FileDescriptor>(*it->second.fd)
                  : open));
  ASSIGN_OR_RETURN(XattrBytes made, AnswerAtOnce(io, run));
  return ReplyXattr(req, size, made.length, made.bytes);
}

co::Co<absl::StatusOr<std::optional<XattrBytes>>> DirCacheFS::ReadSourceXattr(
    Request &request, InodeId id, std::string_view name, size_t size) {
  if (auto it = removed_.Find(id); it != removed_.end()) {
    // Read through the held descriptor (the kernel asks for the ACLs of a
    // removed directory, say, when checking an open of it).
    co_return co_await ReadXattrFdSized(ctx_, request, *it->second.fd, name,
                                        size);
  }
  // Unknown: resolve just this name (a sizing and a read), record it and
  // answer from what was read; a refresh that raced is the backing's own
  // answer to the client's request.
  co_return co_await ResolveXattrForClient(ctx_, request, id, name, size,
                                           OpenFdOf(id));
}

absl::StatusOr<std::optional<XattrBytes>> DirCacheFS::ReadKnownXattr(
    Request &request, InodeId id, std::string_view name, size_t size) {
  // What the cache has is answered without a coroutine (Readlink).
  if (!removed_.Contains(id)) {
    absl::StatusOr<std::optional<std::string>> value = GetXattr(ctx_, id, name);
    if (absl::IsNotFound(value.status())) return std::nullopt;
    RETURN_IF_ERROR(value.status());
    if (value->has_value()) {
      return XattrBytes{.length = (*value)->size(),
                        .bytes = **std::move(value)};
    }
  }
  InlineIo io;
  co::Request<absl::StatusOr<std::optional<XattrBytes>>> run(
      io, ReadSourceXattr(request, id, name, size));
  return AnswerAtOnce(io, run);
}

// A cached value answers; one the cache does not know is read whole (sized
// once, read once), recorded, and answered from the cache's copy with the
// size the client offered (the length for size 0, ERANGE for room too small,
// as natively). If the value changed between that sizing and read (ERANGE),
// nothing is recorded and the client's own request goes to the backing once,
// with its size: a race is ERANGE to the client as the same two calls on the
// backing are (getxattr(2): "there is a possibility that the attribute value
// may change between the two calls"), and the program asks again. A removed
// object has no cache: its descriptor answers the request once.
absl::Status DirCacheFS::Getxattr(Request &request, FuseRequest &req,
                                  InodeId id, std::string_view name,
                                  size_t size) {
  // Establishes the row exists (ESTALE via RequireAttr() if not) before
  // treating a NotFound from GetXattr() below as "no such xattr"
  // (ENODATA): that call's own NotFound doesn't distinguish a missing row
  // from a present row with no such xattr.
  ASSIGN_OR_RETURN(ReplyAttr row, RequireAttrOrRemoved(request, id));
  // A stub has no xattrs (the kernel asks for its ACLs when checking
  // permissions on it: none, so its mode decides).
  if (IsStub(id)) return req.ReplyErrno(ENODATA);
  bool derived = IsDerivedXattr(ctx_.filesystem, name);
  if (!derived) {
    // Before the cache, which keeps no row for what no object can have.
    std::optional<int> error = KnownErrnoWithoutXattrHandler(ctx_, name);
    if (!error.has_value()) {
      InlineIo io;
      co::Request<absl::StatusOr<int>> run(
          io, ErrnoWithoutXattrHandler(ctx_, name));
      ASSIGN_OR_RETURN(error, AnswerAtOnce(io, run));
    }
    if (*error != 0) return req.ReplyErrno(*error);
  }
  // The kernel keeps an ACL with the inode, whatever its attributes' timeout:
  // dropped before the reply, which it then does not keep.
  // Pinned: FuseAclTest.AnAclIsKeptUnlessInvalidatedWhileItIsRead
  if (absl::StartsWith(name, kAclXattrPrefix) && !IsKnownOutside(id)) {
    DropKernelAttrs(std::to_array({id}), "Getxattr");
  }
  if (ctx_.filesystem.nfs4_acls && name == kAclAccessXattr) {
    return ReplyAcl(request, req, id, size, row.attr.st.st_mode);
  }
  if (IsUserXattr(name)) {
    RETURN_IF_ERROR(AskToRead(request, req, id, row.attr));
  }
  if (derived) return ReplyDerivedXattr(request, req, id, name, size);
  ASSIGN_OR_RETURN(std::optional<XattrBytes> read,
                   ReadKnownXattr(request, id, name, size));
  if (!read.has_value()) return req.ReplyErrno(ENODATA);
  return ReplyXattr(req, size, read->length, read->bytes);
}

namespace {

// The prefix of the trusted.* xattr names (include/uapi/linux/xattr.h:
// XATTR_TRUSTED_PREFIX (Linux v7.3-rc7)).
// Pinned: FilesystemAnswersFactsTest.OnlyBtrfsListsTrustedNamesToAnyone
constexpr std::string_view kTrustedXattrPrefix = "trusted.";

bool IsTrustedXattr(std::string_view name) {
  return absl::StartsWith(name, kTrustedXattrPrefix);
}

// Whether a backing listxattr(2) made as `caller` lists the trusted.* names
// root does: for root, whose backing calls keep the daemon's capabilities
// (as_caller.h's AsCaller), and for a caller /proc shows holding
// CAP_SYS_ADMIN in dcfs's user namespace (Credentials::capabilities: none
// where /proc cannot vouch for them, or where the caller is in another
// user namespace, whose capabilities capable() does not count). Root's
// listing is whole even where it lacks CAP_SYS_ADMIN, a decided limit: an
// overlayfs copy-up lists a lower file's xattrs with its mounter's
// credentials inside the calling task, whose /proc shows the caller's
// (docs/design.md, "Caller credentials", rule 3).
bool ListsTrustedXattrs(const Credentials &caller) {
  return caller.uid == 0 || caller.capabilities.Has(CAP_SYS_ADMIN);
}

// The names of `id`'s xattrs, read as root and recorded with their values as
// RefreshXattrs does (or not: AnswerUnrecorded), or nullopt where the names or
// a value could not be read, as when a writer raced it, and nothing is
// recorded.
absl::StatusOr<std::optional<std::vector<std::string>>> RefreshedXattrNames(
    Context &ctx, Request &request, InodeId id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  CacheFill snapshot = BeginFill(ctx);
  InlineIo io;
  co::Request<absl::StatusOr<std::vector<std::pair<std::string, std::string>>>>
      run(io, ReadXattrs(ctx, request, id));
  absl::StatusOr<std::vector<std::pair<std::string, std::string>>> xattrs =
      AnswerAtOnce(io, run);
  if (!xattrs.ok()) {
    if (!IsXattrRace(xattrs.status())) {
      LOG(WARNING) << "listxattr: could not read the xattrs of inode " << id
                   << ", which the backing filesystem is asked to list: "
                   << xattrs.status();
    }
    return std::nullopt;
  }
  AnswerUnrecorded(ctx, id, "xattrs",
                   FillXattrs(ctx, snapshot, id, *xattrs).status());
  std::vector<std::string> names;
  for (auto &[name, value] : *xattrs) names.push_back(std::move(name));
  return names;
}

// Whether the backing filesystem lists its trusted.* names to `caller`:
// kAnyone for a caller that ListsTrustedXattrs, else the rule of the source's
// file system (the only one served), made at the start: no read at all.
TrustedNamesListedTo TrustedNamesListedToCaller(const Context &ctx,
                                                const Credentials &caller) {
  if (ListsTrustedXattrs(caller)) return TrustedNamesListedTo::kAnyone;
  return ctx.filesystem.trusted_names;
}

}  // namespace

// As Getxattr: the cached names answer; an unknown set is refreshed (one
// listxattr sizing and read, and a getxattr sizing and read per name) and
// answered from what was read; a refresh that fails passes the client's own
// request through once, as the caller. A caller that may be listed fewer
// names than root (ListsTrustedXattrs) is answered without the trusted.*
// names where the backing filesystem's type hides them from it
// (BackingFilesystem::trusted_names), and, for a type dcfs does not know, by
// the backing, as the caller. A removed object's names are listed as the
// caller, through its descriptor.
absl::Status DirCacheFS::Listxattr(Request &request, FuseRequest &req,
                                   InodeId id, size_t size) {
  // See Getxattr(): establishes the row exists (ESTALE via RequireAttr()
  // if not) before relying on ListXattrs()'s own NotFound, which
  // only ever means a missing row here (unlike GetXattr(), it has no
  // "not found" outcome of its own to conflate it with).
  ASSIGN_OR_RETURN(ReplyAttr row, RequireAttrOrRemoved(request, id));
  // None (see Getxattr).
  if (IsStub(id)) {
    return ReplyXattr(req, size, 0, "");
  }
  std::optional<std::vector<std::string>> names;
  if (auto it = removed_.Find(id); it != removed_.end()) {
    ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
    InlineIo io;
    co::Request<absl::StatusOr<XattrBytes>> run(
        io, ListXattrsFdSized(ctx_, request, caller, *it->second.fd, size));
    ASSIGN_OR_RETURN(XattrBytes read, AnswerAtOnce(io, run));
    return ReplyXattr(req, size, read.length, read.bytes);
  }
  ASSIGN_OR_RETURN(names, ListXattrs(ctx_, id));
  // The backing's answer to the client's request, as `caller`.
  auto list_as_caller =
      [&](const Credentials &caller)
          ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) -> absl::Status {
    InlineIo io;
    co::Request<absl::StatusOr<XattrBytes>> run(
        io, ListXattrsSized(ctx_, request, caller, id, size));
    ASSIGN_OR_RETURN(XattrBytes read, AnswerAtOnce(io, run));
    return ReplyXattr(req, size, read.length, read.bytes);
  };
  if (!names.has_value()) {
    // Unknown: refreshed as root, the whole set, which the cache records.
    ASSIGN_OR_RETURN(names, RefreshedXattrNames(ctx_, request, id));
  }
  if (!names.has_value()) {
    // Not all could be read, which a listing of the names need not: the
    // client's own request goes to the backing once, as the caller.
    ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
    return list_as_caller(caller);
  }
  // A server asks for the right to read the object, though a local filesystem
  // asks for none (fs/nfsd/nfs4proc.c:nfsd4_listxattrs). To one who may not,
  // the NFS client gives an error, or by what it remembers of the caller the
  // names without the user.* ones (fs/nfs/nfs4proc.c:nfs4_listxattr_nfs4_user).
  // Pinned: NfsFactsTest.ListingXattrsNeedsTheRightToReadTheObject
  if (absl::c_any_of(*names, IsUserXattr)) {
    RETURN_IF_ERROR(AskToRead(request, req, id, row.attr));
  }
  // The ACL that dcfs makes for the kernel is not the filesystem's to list.
  if (ctx_.filesystem.nfs4_acls) {
    std::erase(*names, kAclAccessXattr);
  }
  const std::vector<std::string> &derived = ctx_.derived_xattr_names;
  // The cache has none of the derived names, which every object lists but a
  // symlink (kernel_facts_nfs_test, EveryObjectButASymlinkListsTheAcl).
  if (!S_ISLNK(row.attr.st.st_mode)) {
    names->insert(names->begin(), derived.begin(), derived.end());
  }
  // The cache holds the names root lists. A caller without CAP_SYS_ADMIN
  // may be listed fewer, as the backing filesystem's type decides
  // (BackingFilesystem::trusted_names): its sizing and its read alike are
  // answered without the trusted.* names where the type hides them, from the
  // cache; where dcfs does not know the type, by the backing, as the caller,
  // and recorded nowhere.
  if (std::ranges::any_of(*names, IsTrustedXattr)) {
    ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
    TrustedNamesListedTo listed = TrustedNamesListedToCaller(ctx_, caller);
    if (listed == TrustedNamesListedTo::kUnknown) return list_as_caller(caller);
    if (listed == TrustedNamesListedTo::kCapSysAdmin) {
      std::erase_if(*names, IsTrustedXattr);
    }
  }
  std::string buf = XattrListBytes(*std::move(names));
  return ReplyXattr(req, size, buf.size(), buf);
}

absl::Status DirCacheFS::Access(FuseRequest &req, InodeId ino, int mask) {
  // Init() refuses a mount without default_permissions, under which the
  // kernel never sends ACCESS (fuse_permission, fs/fuse/dir.c). Should one
  // arrive anyway, deny it: dcfs checks nothing itself, and ENOSYS would
  // make the kernel allow every later access(2) without asking
  // (fc->no_access). Logged at most once a minute: without
  // default_permissions the kernel sends one per access(2) and chdir(2).
  // Read, not pinned: a kernel that sent ACCESS under default_permissions
  // would be answered EACCES here, failing every access(2) and chdir(2) on
  // the mount, loudly.
  LOG_EVERY_N_SEC(ERROR, 60)
      << "ACCESS received: default_permissions is not in effect; denying "
         "(nodeid "
      << static_cast<uint64_t>(ino) << ", mask " << mask << ")";
  return req.ReplyErrno(EACCES);
}

}  // namespace dcfs
