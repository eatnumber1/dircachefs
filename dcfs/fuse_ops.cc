// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/fuse_ops.h"

#include <linux/fs.h>  // FS_IOC_SETFLAGS
#include <sys/stat.h>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "dcfs/context.h"
#include "dcfs/dcfs_ioctl.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/fuse_request.h"
#include "dcfs/fuse_wire.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "fuse_lowlevel.h"

namespace dcfs {
namespace {

// The DirCacheFS a request is for: libfuse hands back the pointer main.cc gave
// fuse_session_new.
DirCacheFS &FsOf(fuse_req_t req) {
  return *static_cast<DirCacheFS *>(fuse_req_userdata(req));
}

// Every request handler goes through this, so it is also where the
// periodic sync point runs: at the start of a request, never in the middle
// of one (see DirCacheFS::MaybeSyncNow). Each caller ends with
// DirCacheFS::FinishSyncPoint, after the reply.
DirCacheFS &GetFS(fuse_req_t req) {
  DirCacheFS &fs = FsOf(req);
  fs.MaybeSyncNow();
  return fs;
}

Ino ToIno(fuse_ino_t ino) { return static_cast<Ino>(ino); }

// libfuse's node id as DirCacheFS's own (the same number).
InodeId ToInodeId(fuse_ino_t ino) { return static_cast<InodeId>(ino); }

// The open flags of the file libfuse's `fi` is (its f_flags at the request).
uint32_t FlagsOf(const fuse_file_info &fi) {
  return static_cast<uint32_t>(fi.flags);
}

// The bits of libfuse's `to_set` that AttrChanges names one by one. libfuse
// passes on others too (FUSE_SET_ATTR_KILL_SGID, lib/fuse_lowlevel.c:
// _do_setattr, libfuse 3.18.2): AttrChanges::unnamed_bits.
constexpr int kNamedSetAttrBits =
    FUSE_SET_ATTR_MODE | FUSE_SET_ATTR_UID | FUSE_SET_ATTR_GID |
    FUSE_SET_ATTR_SIZE | FUSE_SET_ATTR_ATIME | FUSE_SET_ATTR_MTIME |
    FUSE_SET_ATTR_ATIME_NOW | FUSE_SET_ATTR_MTIME_NOW | FUSE_SET_ATTR_CTIME |
    FUSE_SET_ATTR_KILL_SUID;

// The changes libfuse's `to_set` (the bits of FATTR_* it passes on) names.
AttrChanges ToAttrChanges(int to_set) {
  return {.mode = (to_set & FUSE_SET_ATTR_MODE) != 0,
          .uid = (to_set & FUSE_SET_ATTR_UID) != 0,
          .gid = (to_set & FUSE_SET_ATTR_GID) != 0,
          .size = (to_set & FUSE_SET_ATTR_SIZE) != 0,
          .atime = (to_set & FUSE_SET_ATTR_ATIME) != 0,
          .mtime = (to_set & FUSE_SET_ATTR_MTIME) != 0,
          .atime_now = (to_set & FUSE_SET_ATTR_ATIME_NOW) != 0,
          .mtime_now = (to_set & FUSE_SET_ATTR_MTIME_NOW) != 0,
          .ctime = (to_set & FUSE_SET_ATTR_CTIME) != 0,
          .kill_suidgid = (to_set & FUSE_SET_ATTR_KILL_SUID) != 0,
          .unnamed_bits = (to_set & ~kNamedSetAttrBits) != 0};
}

// libfuse's SETATTR (`attr` and `to_set`, and `fi` for FATTR_FH) as a request.
SetattrRequest ToSetattrRequest(const struct stat &attr, int to_set,
                                const fuse_file_info *fi) {
  SetattrRequest request{
      .changes = ToAttrChanges(to_set),
      .mode = attr.st_mode,
      .uid = attr.st_uid,
      .gid = attr.st_gid,
      .size = static_cast<uint64_t>(attr.st_size),
      .atime = static_cast<uint64_t>(attr.st_atim.tv_sec),
      .atimensec = static_cast<uint32_t>(attr.st_atim.tv_nsec),
      .mtime = static_cast<uint64_t>(attr.st_mtim.tv_sec),
      .mtimensec = static_cast<uint32_t>(attr.st_mtim.tv_nsec),
      .ctime = static_cast<uint64_t>(attr.st_ctim.tv_sec),
      .ctimensec = static_cast<uint32_t>(attr.st_ctim.tv_nsec)};
  if (fi != nullptr) request.fh = fi->fh;
  return request;
}

// The request's log lines after its handler ran, before the reply (the
// failure line, if any, is FuseRequest::ReplyFailureAndLogIfNotOk's).
// `backing_calls`: how many times it reached the backing filesystem. The
// idle line needs the clock, so it is read only for such a request.
void LogRequest(DirCacheFS &fs, const ProtocolRequest &request,
                const absl::Status &status, uint64_t backing_calls) {
  if (backing_calls > 0) {
    fs.NoteBackingAccess(fs.context().first_backing_call,
                         fs.context().first_backing_at);
    // VLOG evaluates its operands only when enabled.
    VLOG(1) << request << " reached the backing: " << backing_calls
            << " calls, the first " << fs.context().first_backing_call;
  }
  VLOG(2) << request << " -> "
          << (status.ok() ? std::string("OK") : status.ToString());
}

// Serves one request as one frame of the protocol events (see
// dcfs/protocol_events.h): it begins after GetFS's periodic sync point,
// which is a frame of its own, and ends after the reply. `handler(fs, fr)`
// returns the status to reply.
//
// It is also one frame of the runtime invariant checks
// (ProtocolEvents::CheckRequestBegin), around the protocol-event frame: its end
// comes after the reply has been sent.
template <typename Handler>
void Serve(fuse_req_t req, const ProtocolRequest &unnumbered, Handler handler) {
  FuseRequest fr(req);
  DirCacheFS &fs = GetFS(req);
  Context &ctx = fs.context();
  // SessionLoop published the request's unique before libfuse ran this.
  ProtocolRequest request = unnumbered;
  request.unique = ctx.request_unique;
  const uint64_t backing_before = ctx.backing_calls;
  ctx.first_backing_call = {};
  ctx.events->CheckRequestBegin(ctx, fs.bookkeeping(), request);
  // The request interruption points ask about (dcfs/interrupts.h).
  ctx.interrupts->Begin(req);
  {
    RequestScope scope(*ctx.events, ctx, request);
    // A name dcfs.mountpoints names, whose mount is missing if this
    // reaches dcfs, is its empty directory (DirCacheFS::ServeMountpoint).
    std::optional<std::string> mountpoint = fs.MountpointOf(request);
    absl::Status status =
        scope.Finish(mountpoint.has_value()
                         ? fs.ServeMountpoint(fr, request, *mountpoint,
                                              [&] { return handler(fs, fr); })
                         : handler(fs, fr));
    // Before the next request can reach a nodeid the request gave its row
    // back to without an entry reply (a listing's), or the invariant
    // checks read it.
    fs.SettleReinstated();
    fs.ReconcileUnmarked();
    LogRequest(fs, request, status, ctx.backing_calls - backing_before);
    fr.ReplyFailureAndLogIfNotOk(status);
    ctx.events->Replied(ctx, fr.replied() ? fr.errno_sent() : kNotReplied);
  }
  ctx.interrupts->End();
  ctx.events->CheckRequestEnd(ctx, fs.bookkeeping(), request);
  fs.FinishSyncPoint();
}

// `userdata` is the DirCacheFS main.cc gave fuse_session_new, `conn` libfuse's
// own (do_init).
void Init(void *userdata, fuse_conn_info *conn) {
  absl::Status s = static_cast<DirCacheFS *>(userdata)->Init(*conn);
  if (s.ok()) return;
  LOG(ERROR) << s;
  // libfuse gives init() no way to fail the INIT. A wanted flag not in
  // capable_ext is what it refuses (do_init's want_flags_valid): EPROTO to
  // the kernel, the session ended, and SessionLoop::Run returns an EPROTO
  // status.
  // This is the only place dcfs refuses an INIT. capable_ext is libfuse's
  // translation of the kernel's flags into the FUSE_CAP_* bits it defines,
  // the highest of which libfuse 3.18.2 defines is bit 31, so whatever the
  // kernel offers the highest unoffered bit is bit 63: there is always one
  // to want (InitOfferingEveryFlagIsStillRefused offers every kernel flag).
  conn->want_ext |= std::bit_floor(~conn->capable_ext);
}

void Destroy(void *userdata) {
  auto *fs = static_cast<DirCacheFS *>(userdata);
  // The cache is discarded (main.cc renames it aside), so
  // there is nothing to record, and no invariant of it to check.
  if (!fs->CacheFailure().ok()) return;
  fs->context().events->CheckDestroying(fs->context(), fs->bookkeeping());
  absl::Status s = fs->Destroy();
  LOG_IF(ERROR, !s.ok()) << s;
  fs->context().events->CheckDestroyed(fs->context(), fs->bookkeeping());
}

void Lookup(fuse_req_t req, fuse_ino_t parent, const char *name) {
  Serve(req, {.op = Op::kLookup, .ino = ToIno(parent), .name = name},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Lookup(fr, ToInodeId(parent), name);
        });
}

// FORGET and BATCH_FORGET are no protocol-event frame (they change nothing
// the model has), but they are invariant-check frames like any request.
void Forget(fuse_req_t req, fuse_ino_t ino, uint64_t nlookup) {
  FuseRequest fr(req);
  DirCacheFS &fs = GetFS(req);
  Context &ctx = fs.context();
  const ProtocolRequest request{
      .op = Op::kForget, .ino = ToIno(ino), .unique = ctx.request_unique};
  ctx.events->CheckRequestBegin(ctx, fs.bookkeeping(), request);
  ctx.events->CheckForgetting(ctx, fs.bookkeeping(), ino, nlookup);
  fs.Forget(fr, ToInodeId(ino), nlookup);
  ctx.events->CheckRequestEnd(ctx, fs.bookkeeping(), request);
  fs.FinishSyncPoint();
}

// `forgets` points into the request's buffer (libfuse's do_batch_forget).
void ForgetMulti(fuse_req_t req, size_t count, fuse_forget_data *forgets) {
  FuseRequest fr(req);
  DirCacheFS &fs = GetFS(req);
  Context &ctx = fs.context();
  const ProtocolRequest request{.op = Op::kBatchForget,
                                .ino = count > 0 ? ToIno(forgets[0].ino) : 0,
                                .unique = ctx.request_unique};
  ctx.events->CheckRequestBegin(ctx, fs.bookkeeping(), request);
  for (size_t i = 0; i < count; ++i) {
    ctx.events->CheckForgetting(ctx, fs.bookkeeping(), forgets[i].ino,
                                forgets[i].nlookup);
  }
  std::vector<ForgetOne> batch;
  batch.reserve(count);
  for (const fuse_forget_data &forget : std::span(forgets, count)) {
    batch.push_back({.nodeid = forget.ino, .nlookup = forget.nlookup});
  }
  fs.ForgetMulti(fr, batch);
  ctx.events->CheckRequestEnd(ctx, fs.bookkeeping(), request);
  fs.FinishSyncPoint();
}

void Getattr(fuse_req_t req, fuse_ino_t ino, fuse_file_info * /*fi*/) {
  Serve(req, {.op = Op::kGetattr, .ino = ToIno(ino)},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Getattr(fr, ToInodeId(ino));
        });
}

void Setattr(fuse_req_t req, fuse_ino_t ino, struct stat *attr, int to_set,
             fuse_file_info *fi) {
  Serve(req,
        {.op = Op::kSetattr,
         .ino = ToIno(ino),
         .flags = static_cast<unsigned int>(to_set)},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Setattr(fr, ToInodeId(ino),
                            ToSetattrRequest(*attr, to_set, fi));
        });
}

void Readlink(fuse_req_t req, fuse_ino_t ino) {
  Serve(req, {.op = Op::kReadlink, .ino = ToIno(ino)},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Readlink(fr, ToInodeId(ino));
        });
}

void Mknod(fuse_req_t req, fuse_ino_t parent, const char *name, mode_t mode,
           dev_t rdev) {
  Serve(req, {.op = Op::kMknod, .ino = ToIno(parent), .name = name},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Mknod(fr, ToInodeId(parent), name, mode, rdev);
        });
}

void Mkdir(fuse_req_t req, fuse_ino_t parent, const char *name, mode_t mode) {
  Serve(req, {.op = Op::kMkdir, .ino = ToIno(parent), .name = name},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Mkdir(fr, ToInodeId(parent), name, mode);
        });
}

void Unlink(fuse_req_t req, fuse_ino_t parent, const char *name) {
  Serve(req, {.op = Op::kUnlink, .ino = ToIno(parent), .name = name},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Unlink(fr, ToInodeId(parent), name);
        });
}

void Rmdir(fuse_req_t req, fuse_ino_t parent, const char *name) {
  Serve(req, {.op = Op::kRmdir, .ino = ToIno(parent), .name = name},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Rmdir(fr, ToInodeId(parent), name);
        });
}

void Symlink(fuse_req_t req, const char *link, fuse_ino_t parent,
             const char *name) {
  Serve(req, {.op = Op::kSymlink, .ino = ToIno(parent), .name = name},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Symlink(fr, link, ToInodeId(parent), name);
        });
}

void Rename(fuse_req_t req, fuse_ino_t parent, const char *name,
            fuse_ino_t newparent, const char *newname, unsigned int flags) {
  Serve(req,
        {.op = Op::kRename,
         .ino = ToIno(parent),
         .name = name,
         .newparent = ToIno(newparent),
         .newname = newname,
         .flags = flags},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Rename(fr, ToInodeId(parent), name, ToInodeId(newparent),
                           newname, flags);
        });
}

void Link(fuse_req_t req, fuse_ino_t ino, fuse_ino_t newparent,
          const char *newname) {
  // The link of an unnamed O_TMPFILE file is, to the new parent, a create
  // (the protocol events' kLinkTmpfile), retired or not: a removed object
  // the kernel sends a LINK of is one (vfs_link refuses any other inode
  // with no link left before FUSE sees it: I_LINKABLE). The op names the
  // request to the protocol events and the log only.
  DirCacheFS &fs = FsOf(req);
  const bool unnamed = fs.IsUnnamedTmpfile(ToInodeId(ino)) ||
                       fs.bookkeeping().IsRemoved(ToIno(ino));
  Serve(req,
        {.op = unnamed ? Op::kLinkTmpfile : Op::kLink,
         .ino = ToIno(ino),
         .newparent = ToIno(newparent),
         .newname = newname},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Link(fr, ToInodeId(ino), ToInodeId(newparent), newname);
        });
}

// Each op below that takes a fuse_file_info is given libfuse's own (a local
// of its do_* handler), never null, unlike Getattr and Setattr above.
void Open(fuse_req_t req, fuse_ino_t ino, fuse_file_info *fi) {
  Serve(req, {.op = Op::kOpen, .ino = ToIno(ino)},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Open(fr, ToInodeId(ino), {.flags = FlagsOf(*fi)});
        });
}

void Read(fuse_req_t req, fuse_ino_t ino, size_t size, off_t off,
          fuse_file_info *fi) {
  Serve(req, {.op = Op::kRead, .ino = ToIno(ino)},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Read(fr, ToInodeId(ino),
                         {.fh = fi->fh,
                          .offset = static_cast<uint64_t>(off),
                          .size = static_cast<uint32_t>(size),
                          .flags = FlagsOf(*fi)});
        });
}

void Write(fuse_req_t req, fuse_ino_t ino, const char *buf, size_t size,
           off_t off, fuse_file_info *fi) {
  Serve(req, {.op = Op::kWrite, .ino = ToIno(ino)},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Write(fr, ToInodeId(ino),
                          {.fh = fi->fh,
                           .offset = static_cast<uint64_t>(off),
                           .data = std::span<const char>(buf, size),
                           .flags = FlagsOf(*fi),
                           .cache = fi->writepage != 0});
        });
}

void Flush(fuse_req_t req, fuse_ino_t ino, fuse_file_info *fi) {
  Serve(req, {.op = Op::kFlush, .ino = ToIno(ino)},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Flush(fr, ToInodeId(ino),
                          {.fh = fi->fh, .lock_owner = fi->lock_owner});
        });
}

void Release(fuse_req_t req, fuse_ino_t ino, fuse_file_info *fi) {
  Serve(req, {.op = Op::kRelease, .ino = ToIno(ino)},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Release(fr, ToInodeId(ino),
                            {.fh = fi->fh,
                             .flags = FlagsOf(*fi),
                             .flush = fi->flush != 0,
                             .flock_unlock = fi->flock_release != 0,
                             .lock_owner = fi->lock_owner});
        });
}

void Fsync(fuse_req_t req, fuse_ino_t ino, int datasync, fuse_file_info *fi) {
  Serve(req, {.op = Op::kFsync, .ino = ToIno(ino)},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Fsync(fr, ToInodeId(ino),
                          {.fh = fi->fh, .datasync = datasync != 0});
        });
}

// OPENDIR, READDIR, READDIRPLUS and RELEASEDIR read none of libfuse's
// fuse_file_info.
void Opendir(fuse_req_t req, fuse_ino_t ino, fuse_file_info * /*fi*/) {
  Serve(req, {.op = Op::kOpendir, .ino = ToIno(ino)},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Opendir(fr, ToInodeId(ino));
        });
}

void Readdir(fuse_req_t req, fuse_ino_t ino, size_t size, off_t off,
             fuse_file_info * /*fi*/) {
  Serve(req, {.op = Op::kReaddir, .ino = ToIno(ino), .offset = off},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Readdir(fr, ToInodeId(ino), size, off);
        });
}

void Readdirplus(fuse_req_t req, fuse_ino_t ino, size_t size, off_t off,
                 fuse_file_info * /*fi*/) {
  Serve(req, {.op = Op::kReaddirplus, .ino = ToIno(ino), .offset = off},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Readdirplus(fr, ToInodeId(ino), size, off);
        });
}

void Releasedir(fuse_req_t req, fuse_ino_t ino, fuse_file_info * /*fi*/) {
  Serve(req, {.op = Op::kReleasedir, .ino = ToIno(ino)},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Releasedir(fr, ToInodeId(ino));
        });
}

void Fsyncdir(fuse_req_t req, fuse_ino_t ino, int datasync,
              fuse_file_info * /*fi*/) {
  Serve(req, {.op = Op::kFsyncdir, .ino = ToIno(ino)},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Fsyncdir(fr, ToInodeId(ino), {.datasync = datasync != 0});
        });
}

void Statfs(fuse_req_t req, fuse_ino_t ino) {
  Serve(req, {.op = Op::kStatfs, .ino = ToIno(ino)},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Statfs(fr, ToInodeId(ino));
        });
}

void Setxattr(fuse_req_t req, fuse_ino_t ino, const char *name,
              const char *value, size_t size, int flags) {
  Serve(req, {.op = Op::kSetxattr, .ino = ToIno(ino)},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Setxattr(fr, ToInodeId(ino), name,
                             std::string_view(value, size), flags);
        });
}

void Getxattr(fuse_req_t req, fuse_ino_t ino, const char *name, size_t size) {
  Serve(req, {.op = Op::kGetxattr, .ino = ToIno(ino)},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Getxattr(fr, ToInodeId(ino), name, size);
        });
}

void Listxattr(fuse_req_t req, fuse_ino_t ino, size_t size) {
  Serve(req, {.op = Op::kListxattr, .ino = ToIno(ino)},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Listxattr(fr, ToInodeId(ino), size);
        });
}

void Removexattr(fuse_req_t req, fuse_ino_t ino, const char *name) {
  Serve(req, {.op = Op::kRemovexattr, .ino = ToIno(ino)},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Removexattr(fr, ToInodeId(ino), name);
        });
}

void Access(fuse_req_t req, fuse_ino_t ino, int mask) {
  Serve(req, {.op = Op::kAccess, .ino = ToIno(ino)},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Access(fr, ToInodeId(ino), mask);
        });
}

void Create(fuse_req_t req, fuse_ino_t parent, const char *name, mode_t mode,
            fuse_file_info *fi) {
  Serve(req, {.op = Op::kCreate, .ino = ToIno(parent), .name = name},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Create(fr, ToInodeId(parent),
                           {.name = name,
                            .flags = FlagsOf(*fi),
                            .mode = mode,
                            .umask = fuse_req_ctx(req)->umask});
        });
}

void Fallocate(fuse_req_t req, fuse_ino_t ino, int mode, off_t offset,
               off_t length, fuse_file_info *fi) {
  Serve(req, {.op = Op::kFallocate, .ino = ToIno(ino)},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Fallocate(fr, ToInodeId(ino),
                              {.fh = fi->fh,
                               .offset = static_cast<uint64_t>(offset),
                               .length = static_cast<uint64_t>(length),
                               .mode = static_cast<uint32_t>(mode)});
        });
}

void CopyFileRange(fuse_req_t req, fuse_ino_t ino_in, off_t off_in,
                   fuse_file_info *fi_in, fuse_ino_t ino_out, off_t off_out,
                   fuse_file_info *fi_out, size_t len, int flags) {
  Serve(req, {.op = Op::kCopyFileRange, .ino = ToIno(ino_out)},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.CopyFileRange(fr, ToInodeId(ino_in),
                                  {.fh_in = fi_in->fh,
                                   .off_in = off_in,
                                   .nodeid_out = ino_out,
                                   .fh_out = fi_out->fh,
                                   .off_out = off_out,
                                   .length = len,
                                   .flags = static_cast<uint64_t>(flags)});
        });
}

void Lseek(fuse_req_t req, fuse_ino_t ino, off_t off, int whence,
           fuse_file_info *fi) {
  Serve(req, {.op = Op::kLseek, .ino = ToIno(ino)},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Lseek(fr, ToInodeId(ino),
                          {.fh = fi->fh,
                           .offset = off,
                           .whence = static_cast<uint32_t>(whence)});
        });
}

// DCFS_IOC_SYNC, on any node and from a 32-bit caller too (it has no
// argument): a sync point of its own, between requests as the periodic
// one, which GetFS runs first, is (DirCacheFS::SyncNow). It is no step of a
// request on a node, so it is no request frame of the protocol events,
// whose sync point frame stands alone, and it touches no node of its own.
void SyncIoctl(fuse_req_t req) {
  FuseRequest fr(req);
  DirCacheFS &fs = GetFS(req);
  absl::Status synced = fs.SyncNow();
  if (synced.ok()) {
    absl::Status replied = fr.ReplyIoctl(0, "");
    LOG_IF(ERROR, !replied.ok()) << "DCFS_IOC_SYNC: " << replied;
  } else {
    // The program asked and is told; the daemon carries on (unless the
    // cache's durable point failed, which ends the run as any does).
    // SyncNow logged the failure: a backing's through WarnFailedSync's
    // limit, the cache's at ERROR.
    absl::Status replied = fr.ReplyFailure(synced);
    LOG_IF(ERROR, !replied.ok()) << "DCFS_IOC_SYNC: " << replied;
  }
  fs.FinishSyncPoint();
}

void Ioctl(fuse_req_t req, fuse_ino_t ino, unsigned int cmd, void *arg,
           fuse_file_info * /*fi*/, unsigned flags, const void *in_buf,
           size_t in_bufsz, size_t out_bufsz) {
  if (cmd == kDcfsIocSync) {
    SyncIoctl(req);
    return;
  }
  int ioctl_arg = 0;
  if (cmd == FS_IOC_SETFLAGS && in_bufsz >= sizeof(ioctl_arg)) {
    std::memcpy(&ioctl_arg, in_buf, sizeof(ioctl_arg));
  }
  Serve(req,
        {.op = Op::kIoctl,
         .ino = ToIno(ino),
         .flags = cmd,
         .ioctl_arg = ioctl_arg},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Ioctl(
              fr, ToInodeId(ino), cmd, reinterpret_cast<uint64_t>(arg), flags,
              std::string_view(static_cast<const char *>(in_buf), in_bufsz),
              out_bufsz);
        });
}

void Tmpfile(fuse_req_t req, fuse_ino_t parent, mode_t mode,
             fuse_file_info *fi) {
  Serve(req, {.op = Op::kTmpfile, .ino = ToIno(parent)},
        [&](DirCacheFS &fs, FuseRequest &fr) {
          return fs.Tmpfile(fr, ToInodeId(parent),
                            {.flags = FlagsOf(*fi),
                             .mode = mode,
                             .umask = fuse_req_ctx(req)->umask});
        });
}

}  // namespace

fuse_lowlevel_ops MakeFuseOps() {
  fuse_lowlevel_ops ops = {};
  ops.init = Init;
  ops.destroy = Destroy;
  ops.lookup = Lookup;
  ops.forget = Forget;
  ops.forget_multi = ForgetMulti;
  ops.getattr = Getattr;
  ops.setattr = Setattr;
  ops.readlink = Readlink;
  ops.mknod = Mknod;
  ops.mkdir = Mkdir;
  ops.unlink = Unlink;
  ops.rmdir = Rmdir;
  ops.symlink = Symlink;
  ops.rename = Rename;
  ops.link = Link;
  ops.open = Open;
  ops.read = Read;
  ops.write = Write;
  ops.flush = Flush;
  ops.release = Release;
  ops.fsync = Fsync;
  ops.opendir = Opendir;
  ops.readdir = Readdir;
  ops.readdirplus = Readdirplus;
  ops.releasedir = Releasedir;
  ops.fsyncdir = Fsyncdir;
  ops.statfs = Statfs;
  ops.setxattr = Setxattr;
  ops.getxattr = Getxattr;
  ops.listxattr = Listxattr;
  ops.removexattr = Removexattr;
  ops.access = Access;
  ops.create = Create;
  ops.fallocate = Fallocate;
  ops.copy_file_range = CopyFileRange;
  ops.lseek = Lseek;
  ops.ioctl = Ioctl;
  ops.tmpfile = Tmpfile;
  return ops;
}

}  // namespace dcfs
