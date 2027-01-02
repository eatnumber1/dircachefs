// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/fuse_dispatch.h"

#include <asm-generic/errno.h>
#include <linux/fs.h>  // FS_IOC_SETFLAGS
#include <sys/types.h>

#include <cerrno>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include "absl/base/thread_annotations.h"
#include "absl/functional/overload.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/clock_reading.h"
#include "bedrock/ret_check.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "dcfs/context.h"
#include "dcfs/dcfs_ioctl.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/disk_wait.h"
#include "dcfs/fuse_request.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/stats.h"
#include "fusewire/fuse_wire.h"

namespace dcfs {
namespace {

// One request being served: the DirCacheFS serving it, where its reply goes,
// and the request as fuse_wire decoded it.
struct Incoming {
  DirCacheFS &fs;
  ReplySink &sink;
  const DecodedRequest &request;
  [[no_unique_address]] NoLockHeld no_lock;

  // The header's node id, as DirCacheFS and the protocol events name it.
  InodeId node() const { return static_cast<InodeId>(request.header.nodeid); }
  Ino ino() const { return static_cast<Ino>(request.header.nodeid); }
};

// The request's log lines after its handler ran, before the reply (the
// failure line, if any, is FuseRequest::ReplyFailureAndLogIfNotOk's).
// The idle line needs the clock, so it is read only for one that reached the
// backing filesystem.
void LogRequest(DirCacheFS &fs, const ProtocolRequest &request,
                const absl::Status &status, const Request &state) {
  if (state.backing_calls > 0) {
    // Without a time no idle one is told, of this access or the next, and
    // RunDueSyncPoint, which reads the clock after it, logs why.
    fs.NoteBackingAccess(state.first_backing_call,
                         state.first_backing_at.TimeOrInfinitePast());
    // VLOG evaluates its operands only when enabled.
    VLOG(1) << request << " reached the backing: " << state.backing_calls
            << " calls, the first " << state.first_backing_call;
  }
  VLOG(2) << request << " -> "
          << (status.ok() ? std::string("OK") : status.ToString());
}

// Whether `op` ends an open, or one descriptor of it, and so is served even if
// the owners could not be forgotten (DirCacheFS::FollowOverflowIds): the kernel
// sends a release once and ignores its error, and a flush's error is the
// program's close(2)'s. None of them shows an owner. The last release records
// one, which the next request forgets if it can: the change is still
// unrecorded. Nor does one change what a removed object's row says, if it may
// have one again (DirCacheFS::SettleReinstated).
bool EndsAnOpen(Op op) {
  return op == Op::kFlush || op == Op::kRelease || op == Op::kReleasedir;
}

// What is owed since an earlier request, before `request` is served. An error:
// it is not to be.
absl::Status CatchUp(DirCacheFS &fs, Request &state,
                     const ProtocolRequest &request)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  absl::Status followed = fs.FollowOverflowIds();
  if (!followed.ok()) {
    if (!EndsAnOpen(request.op)) return followed;
    LOG_EVERY_N_SEC(WARNING, 60) << request << " is served: " << followed;
  }
  // What an earlier request's settle could not read: a removed object that may
  // have a row again would be served as one with none, and a change of it leave
  // its row, and what that says, as they were.
  bool settled = !fs.HasReinstated() || EndsAnOpen(request.op) ||
                 fs.SettleReinstated(state);
  if (settled) return absl::OkStatus();
  return ErrnoToStatus(
      EIO, "Could not read whether a removed object has its row again");
}

void AnswerAsTheSource(const DirCacheFS &fs, absl::Status &status) {
  if (!status.ok()) status = fs.AsTheSourceAnswers(std::move(status));
}

// dcfs's state of the request that `in` brings, which has done nothing yet.
Request Begun(const Incoming &in) {
  return {.unique = in.request.header.unique,
          .interrupts = in.fs.context().interrupts};
}

// A request that is being served, before its first half (ServeFromCache) and in
// its second (Serve).
struct Frame {
  Frame(const Incoming &incoming, const ProtocolRequest &unnumbered)
      : in(incoming),
        fr(incoming.sink, incoming.request),
        state(Begun(incoming)),
        request(unnumbered),
        arrived(incoming.fs.context().now()) {
    request.unique = state.unique;
    in.fs.spinups().Begins(arrived);
  }

  const Incoming &in;
  FuseRequest fr;
  Request state;
  ProtocolRequest request;
  ClockReading arrived;
};

// The end of `frame`, whose handler gave `status`: the reply, if that is still
// to be sent, and who hears of it.
void EndFrame(Frame &frame, const absl::Status &status) {
  DirCacheFS &fs = frame.in.fs;
  LogRequest(fs, frame.request, status, frame.state);
  frame.fr.ReplyFailureAndLogIfNotOk(status);
  int errnum = frame.fr.replied() ? frame.fr.errno_sent() : kNotReplied;
  fs.context().events->Replied(fs.context(), errnum);
  fs.spinups().Answered(frame.request, frame.state.backing_calls != 0,
                        frame.state.kernel_has_name, errnum, frame.arrived);
}

// The first half of a request: answers it if the cache has the whole answer,
// with the same events as Serve, and says whether it did. It may not wait for a
// disk of the source, so clang refuses it whatever could. If it did not, it
// changed nothing and no observer heard of the request: Serve serves it whole.
//
// `find(fs, state)` gives the answer, or nothing, and only reads;
// `send(fs, fr, answer)` replies it and returns the status.
template <typename Find, typename Send>
bool ServeFromCache(Frame &frame, Find find, Send send) {
  DirCacheFS &fs = frame.in.fs;
  if (!fs.OwesNothingFor(frame.request)) return false;
  auto answer = find(fs, frame.state);
  if (!answer.has_value()) return false;
  Context &ctx = fs.context();
  ctx.events->CheckRequestBegin(ctx, fs.bookkeeping(), frame.request);
  {
    RequestScope scope(*ctx.events, ctx, frame.request);
    EndFrame(frame, scope.Finish(send(fs, frame.fr, *answer)));
  }
  ctx.events->CheckRequestEnd(ctx, fs.bookkeeping(), frame.request);
  return true;
}

// Serves one request as one frame of the protocol events (see
// dcfs/protocol_events.h), which ends after the reply; a periodic sync
// point after it is a frame of its own (AfterRequest).
// `handler(fs, state, fr)` returns the status to reply.
//
// It is also one frame of the runtime invariant checks
// (ProtocolEvents::CheckRequestBegin), around the protocol-event frame: its end
// comes after the reply has been sent.
template <typename Handler>
void Serve(Frame &frame, Handler handler) {
  frame.in.no_lock.AssertMayWaitForDisk();
  auto &[in, fr, state, request, arrived] = frame;
  DirCacheFS &fs = in.fs;
  Context &ctx = fs.context();
  ctx.events->CheckRequestBegin(ctx, fs.bookkeeping(), request);
  // The request interruption points ask about (dcfs/interrupts.h).
  state.interrupts->Begin(state.unique, fr.caller_thread());
  {
    RequestScope scope(*ctx.events, ctx, request);
    // A name mountpoints= names, whose mount is missing if this
    // reaches dcfs, is its empty directory (DirCacheFS::ServeMountpoint).
    std::optional<std::string> mountpoint = fs.MountpointOf(request);
    if (!mountpoint.has_value() && ctx.mountpoints.MarksFirstRecords()) {
      fs.LookAtSides(state, request);
    }
    std::optional<absl::Status> failed = fs.TakeFailedMake(fr, request);
    bool of_another = !EndsAnOpen(request.op) && fs.MeansAnotherObject(request);
    absl::Status status = scope.Finish(
        [&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) -> absl::Status {
          if (failed.has_value()) return *std::move(failed);
          if (of_another) return fr.ReplyErrno(ESTALE);
          RETURN_IF_ERROR(CatchUp(fs, state, request));
          if (!mountpoint.has_value()) return handler(fs, state, fr);
          return fs.ServeMountpoint(
              state, fr, request, *mountpoint,
              DiskRef<absl::Status()>(
                  [&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
                    return handler(fs, state, fr);
                  }));
        }());
    AnswerAsTheSource(fs, status);
    // Before the next request can reach a nodeid the request gave its row
    // back to without an entry reply (a listing's), or the invariant
    // checks read it.
    fs.SettleReinstated(state);
    fs.ReconcileUnmarked();
    EndFrame(frame, status);
  }
  state.interrupts->End();
  ctx.events->CheckRequestEnd(ctx, fs.bookkeeping(), request);
}

// One that has no first half yet.
template <typename Handler>
void Serve(const Incoming &in, const ProtocolRequest &unnumbered,
           Handler handler) {
  Frame frame(in, unnumbered);
  Serve(frame, handler);
}

void Lookup(const Incoming &in, const LookupRequest &r) {
  Serve(in, {.op = Op::kLookup, .ino = in.ino(), .name = r.name},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Lookup(state, fr, in.node(), r.name);
            });
}

// FORGET and BATCH_FORGET are no protocol-event frame (they change nothing
// the model has), but they are invariant-check frames like any request.
void Forget(const Incoming &in, const ForgetRequest &r) {
  in.no_lock.AssertMayWaitForDisk();
  FuseRequest fr(in.sink, in.request);
  DirCacheFS &fs = in.fs;
  Context &ctx = fs.context();
  fs.spinups().Begins(ctx.now());
  Request state = Begun(in);
  ProtocolRequest request{
      .op = Op::kForget, .ino = in.ino(), .unique = state.unique};
  ctx.events->CheckRequestBegin(ctx, fs.bookkeeping(), request);
  ctx.events->CheckForgetting(ctx, fs.bookkeeping(), in.request.header.nodeid,
                              r.nlookup);
  fs.Forget(state, fr, in.node(), r.nlookup);
  ctx.events->CheckRequestEnd(ctx, fs.bookkeeping(), request);
}

void ForgetMulti(const Incoming &in, const BatchForgetRequest &r) {
  in.no_lock.AssertMayWaitForDisk();
  FuseRequest fr(in.sink, in.request);
  DirCacheFS &fs = in.fs;
  Context &ctx = fs.context();
  fs.spinups().Begins(ctx.now());
  Request state = Begun(in);
  ProtocolRequest request{
      .op = Op::kBatchForget,
      .ino = r.forgets.empty() ? 0 : static_cast<Ino>(r.forgets[0].nodeid),
      .unique = state.unique};
  ctx.events->CheckRequestBegin(ctx, fs.bookkeeping(), request);
  for (const ForgetOne &forget : r.forgets) {
    ctx.events->CheckForgetting(ctx, fs.bookkeeping(), forget.nodeid,
                                forget.nlookup);
  }
  fs.ForgetMulti(state, fr, r.forgets);
  ctx.events->CheckRequestEnd(ctx, fs.bookkeeping(), request);
}

void Getattr(const Incoming &in, const GetattrRequest & /*r*/) {
  Frame frame(in, {.op = Op::kGetattr, .ino = in.ino()});
  bool served = ServeFromCache(
      frame,
      [&](DirCacheFS &fs, Request &state) {
        return fs.AttrsFromCache(state, in.node());
      },
      [](DirCacheFS &fs, FuseRequest &fr, const EntryReply &entry) {
        return fs.ReplyAttrsFromCache(fr, entry);
      });
  if (served) return;
  Serve(frame,
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Getattr(state, fr, in.node());
            });
}

void Setattr(const Incoming &in, const SetattrRequest &r) {
  Serve(
      in,
      {.op = Op::kSetattr, .ino = in.ino(), .flags = NamedValidBits(r.changes)},
      [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
          ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
            return fs.Setattr(state, fr, in.node(), r);
          });
}

void Readlink(const Incoming &in, const ReadlinkRequest & /*r*/) {
  Serve(in, {.op = Op::kReadlink, .ino = in.ino()},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Readlink(state, fr, in.node());
            });
}

void Mknod(const Incoming &in, const MknodRequest &r) {
  Serve(in, {.op = Op::kMknod, .ino = in.ino(), .name = r.name},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Mknod(state, fr, in.node(), r.name, r.mode, r.rdev);
            });
}

void Mkdir(const Incoming &in, const MkdirRequest &r) {
  Serve(in, {.op = Op::kMkdir, .ino = in.ino(), .name = r.name},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Mkdir(state, fr, in.node(), r.name, r.mode);
            });
}

void Unlink(const Incoming &in, const UnlinkRequest &r) {
  Serve(in, {.op = Op::kUnlink, .ino = in.ino(), .name = r.name},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Unlink(state, fr, in.node(), r.name);
            });
}

void Rmdir(const Incoming &in, const RmdirRequest &r) {
  Serve(in, {.op = Op::kRmdir, .ino = in.ino(), .name = r.name},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Rmdir(state, fr, in.node(), r.name);
            });
}

void Symlink(const Incoming &in, const SymlinkRequest &r) {
  Serve(in, {.op = Op::kSymlink, .ino = in.ino(), .name = r.name},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Symlink(state, fr, r.target, in.node(), r.name);
            });
}

void Rename(const Incoming &in, const RenameRequest &r) {
  Serve(in,
        {.op = Op::kRename,
         .ino = in.ino(),
         .name = r.oldname,
         .newparent = static_cast<Ino>(r.newdir),
         .newname = r.newname,
         .flags = r.flags},
        [&](DirCacheFS &fs, Request &state,
            FuseRequest &fr) ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
          return fs.Rename(state, fr, in.node(), r.oldname,
                           static_cast<InodeId>(r.newdir), r.newname, r.flags);
        });
}

void Link(const Incoming &in, const LinkRequest &r) {
  // The link of an unnamed O_TMPFILE file is, to the new parent, a create
  // (the protocol events' kLinkTmpfile), retired or not: a removed object
  // the kernel sends a LINK of is one (vfs_link refuses any other inode
  // with no link left before FUSE sees it: I_LINKABLE). The op names the
  // request to the protocol events and the log only.
  auto src = static_cast<InodeId>(r.oldnodeid);
  bool unnamed = in.fs.IsUnnamedTmpfile(src) ||
                 in.fs.bookkeeping().IsRemoved(static_cast<Ino>(r.oldnodeid));
  Serve(in,
        {.op = unnamed ? Op::kLinkTmpfile : Op::kLink,
         .ino = static_cast<Ino>(r.oldnodeid),
         .newparent = in.ino(),
         .newname = r.newname},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Link(state, fr, src, in.node(), r.newname);
            });
}

void Open(const Incoming &in, const OpenRequest &r) {
  Serve(in, {.op = Op::kOpen, .ino = in.ino()},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Open(state, fr, in.node(), r);
            });
}

void Read(const Incoming &in, const ReadRequest &r) {
  Serve(in, {.op = Op::kRead, .ino = in.ino()},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Read(state, fr, in.node(), r);
            });
}

void Write(const Incoming &in, const WriteRequest &r) {
  Serve(in, {.op = Op::kWrite, .ino = in.ino()},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Write(state, fr, in.node(), r);
            });
}

void Flush(const Incoming &in, const FlushRequest &r) {
  Serve(in, {.op = Op::kFlush, .ino = in.ino()},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Flush(state, fr, in.node(), r);
            });
}

void Release(const Incoming &in, const ReleaseRequest &r) {
  Serve(in, {.op = Op::kRelease, .ino = in.ino()},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Release(state, fr, in.node(), r);
            });
}

void Fsync(const Incoming &in, const FsyncRequest &r) {
  Serve(in, {.op = Op::kFsync, .ino = in.ino()},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Fsync(state, fr, in.node(), r);
            });
}

void Opendir(const Incoming &in, const OpendirRequest &r) {
  Serve(in, {.op = Op::kOpendir, .ino = in.ino()},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Opendir(state, fr, in.node(), r);
            });
}

void Readdir(const Incoming &in, const ReaddirRequest &r) {
  auto off = static_cast<off_t>(r.offset);
  Serve(in, {.op = Op::kReaddir, .ino = in.ino(), .offset = off},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Readdir(state, fr, in.node(), r.fh, r.size, off);
            });
}

void Readdirplus(const Incoming &in, const ReaddirplusRequest &r) {
  auto off = static_cast<off_t>(r.offset);
  Serve(in, {.op = Op::kReaddirplus, .ino = in.ino(), .offset = off},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Readdirplus(state, fr, in.node(), r.fh, r.size, off);
            });
}

void Releasedir(const Incoming &in, const ReleasedirRequest &r) {
  Serve(in, {.op = Op::kReleasedir, .ino = in.ino()},
        [&](DirCacheFS &fs, Request & /*state*/, FuseRequest &fr) {
          return fs.Releasedir(fr, in.node(), r);
        });
}

void Fsyncdir(const Incoming &in, const FsyncdirRequest &r) {
  Serve(in, {.op = Op::kFsyncdir, .ino = in.ino()},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Fsyncdir(state, fr, in.node(), r);
            });
}

void Statfs(const Incoming &in, const StatfsRequest & /*r*/) {
  Serve(in, {.op = Op::kStatfs, .ino = in.ino()},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Statfs(state, fr, in.node());
            });
}

void Setxattr(const Incoming &in, const SetxattrRequest &r) {
  Serve(in, {.op = Op::kSetxattr, .ino = in.ino()},
        [&](DirCacheFS &fs, Request &state,
            FuseRequest &fr) ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
          return fs.Setxattr(state, fr, in.node(), r.name,
                             std::string_view(r.value.data(), r.value.size()),
                             static_cast<int>(r.flags));
        });
}

void Getxattr(const Incoming &in, const GetxattrRequest &r) {
  Serve(in, {.op = Op::kGetxattr, .ino = in.ino()},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Getxattr(state, fr, in.node(), r.name, r.size);
            });
}

void Listxattr(const Incoming &in, const ListxattrRequest &r) {
  Serve(in, {.op = Op::kListxattr, .ino = in.ino()},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Listxattr(state, fr, in.node(), r.size);
            });
}

void Removexattr(const Incoming &in, const RemovexattrRequest &r) {
  Serve(in, {.op = Op::kRemovexattr, .ino = in.ino()},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Removexattr(state, fr, in.node(), r.name);
            });
}

void Access(const Incoming &in, const AccessRequest &r) {
  Serve(in, {.op = Op::kAccess, .ino = in.ino()},
        [&](DirCacheFS &fs, Request & /*state*/, FuseRequest &fr) {
          return fs.Access(fr, in.node(), static_cast<int>(r.mask));
        });
}

void Create(const Incoming &in, const CreateRequest &r) {
  Serve(in, {.op = Op::kCreate, .ino = in.ino(), .name = r.name},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Create(state, fr, in.node(), r);
            });
}

void Fallocate(const Incoming &in, const FallocateRequest &r) {
  Serve(in, {.op = Op::kFallocate, .ino = in.ino()},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Fallocate(state, fr, in.node(), r);
            });
}

void CopyFileRange(const Incoming &in, const CopyFileRangeRequest &r) {
  Serve(in, {.op = Op::kCopyFileRange, .ino = static_cast<Ino>(r.nodeid_out)},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.CopyFileRange(state, fr, in.node(), r);
            });
}

void Lseek(const Incoming &in, const LseekRequest &r) {
  Serve(in, {.op = Op::kLseek, .ino = in.ino()},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Lseek(state, fr, in.node(), r);
            });
}

// DCFS_IOC_SYNC, on any node and from a 32-bit caller too (it has no
// argument): a sync point of its own, between requests as the periodic
// one is (DirCacheFS::SyncNow). It is no step of a
// request on a node, so it is no request frame of the protocol events,
// whose sync point frame stands alone, and it touches no node of its own.
void SyncIoctl(const Incoming &in) {
  in.no_lock.AssertMayWaitForDisk();
  FuseRequest fr(in.sink, in.request);
  DirCacheFS &fs = in.fs;
  fs.spinups().Begins(fs.context().now());
  Request state = Begun(in);
  absl::Status synced = fs.SyncNow(state);
  // The program asked and is told; the daemon carries on (unless the
  // cache's durable point failed, which ends the run as any does). SyncNow
  // logged a failure: a backing's through WarnFailedSync's limit, the
  // cache's at ERROR (but a clock's, which RunDueSyncPoint meets again after
  // this and logs). A failed reply is logged as any request's: at ERROR
  // only if dcfs produced it, not for one the kernel no longer waits for
  // (ENOENT).
  absl::Status replied =
      synced.ok() ? fr.ReplyIoctl(0, "") : fr.ReplyFailure(synced);
  LOG_IF(ERROR, ProducedByDcfs(replied)) << "DCFS_IOC_SYNC: " << replied;
}

// DCFS_IOC_STATS, on any node: what dcfs has counted, from memory. No request
// frame either, and not a request that is counted.
void StatsIoctl(const Incoming &in) {
  FuseRequest fr(in.sink, in.request);
  auto reply = [&]() -> absl::Status {
    absl::StatusOr<absl::Time> now = in.fs.context().now().ToStatusOr();
    if (!now.ok()) return fr.ReplyFailure(now.status());
    // What the disks did since the last request is in the answer.
    in.fs.spinups().Begins(*now);
    Stats stats = StatsOf(in.fs.spinups().ReportAt(*now), *now);
    return fr.ReplyIoctl(
        0, std::string_view(reinterpret_cast<const char *>(&stats),
                            sizeof(stats)));
  };
  absl::Status replied = reply();
  LOG_IF(ERROR, ProducedByDcfs(replied)) << "DCFS_IOC_STATS: " << replied;
}

void Ioctl(const Incoming &in, const FuseIoctlRequest &r) {
  if (r.cmd == kDcfsIocSync) {
    SyncIoctl(in);
    return;
  }
  if (r.cmd == kDcfsIocStats) {
    StatsIoctl(in);
    return;
  }
  int ioctl_arg = 0;
  if (r.cmd == FS_IOC_SETFLAGS && r.in.size() >= sizeof(ioctl_arg)) {
    ioctl_arg = Load<int>(r.in);
  }
  Serve(in,
        {.op = Op::kIoctl,
         .ino = in.ino(),
         .flags = r.cmd,
         .ioctl_arg = ioctl_arg},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Ioctl(state, fr, in.node(), r.cmd, r.arg, r.flags,
                              std::string_view(r.in.data(), r.in.size()),
                              r.out_size);
            });
}

void Tmpfile(const Incoming &in, const TmpfileRequest &r) {
  Serve(in, {.op = Op::kTmpfile, .ino = in.ino()},
        [&](DirCacheFS &fs, Request &state, FuseRequest &fr)
            ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return fs.Tmpfile(state, fr, in.node(), r);
            });
}

// The opcodes libfuse answered ENOSYS, having no op of dcfs's for them
// (locks, BMAP, POLL, STATX, SYNCFS, the DAX mappings, NOTIFY_REPLY, and
// any opcode this protocol does not know: fuse_wire's UnsupportedRequest).
void Unsupported(const Incoming &in) {
  FuseRequest fr(in.sink, in.request);
  // A failed reply is logged as any request's: at ERROR only if dcfs
  // produced it, not for one the kernel no longer waits for (ENOENT).
  fr.ReplyFailureAndLogIfNotOk(fr.ReplyUnsupported());
}

// INIT and DESTROY, which SessionLoop hands to libfuse, and INTERRUPT,
// which it keeps (SessionLoop::ServeMessage): no message of those reaches
// a RequestHandler, so this arm is reached only by a SessionLoop bug, a
// failed RET_CHECK of that invariant (never a crash). The request is still
// answered, so that no caller waits on it.
void NotDispatched(const Incoming &in) {
  FuseRequest fr(in.sink, in.request);
  fr.ReplyFailureAndLogIfNotOk(
      RetCheckFail("SessionLoop hands on no INIT, DESTROY or INTERRUPT")
      << "opcode " << in.request.header.opcode << " reached the dispatcher");
}

}  // namespace

void FuseDispatch::Serve(const DecodedRequest &request, ReplySink &sink) {
  Incoming in{
      .fs = fs_, .sink = sink, .request = request, .no_lock = NoLockHeld()};
  std::visit(absl::Overload{
                 [&](const LookupRequest &r) { Lookup(in, r); },
                 [&](const ForgetRequest &r) { Forget(in, r); },
                 [&](const BatchForgetRequest &r) { ForgetMulti(in, r); },
                 [&](const GetattrRequest &r) { Getattr(in, r); },
                 [&](const SetattrRequest &r) { Setattr(in, r); },
                 [&](const ReadlinkRequest &r) { Readlink(in, r); },
                 [&](const MknodRequest &r) { Mknod(in, r); },
                 [&](const MkdirRequest &r) { Mkdir(in, r); },
                 [&](const UnlinkRequest &r) { Unlink(in, r); },
                 [&](const RmdirRequest &r) { Rmdir(in, r); },
                 [&](const SymlinkRequest &r) { Symlink(in, r); },
                 [&](const RenameRequest &r) { Rename(in, r); },
                 [&](const LinkRequest &r) { Link(in, r); },
                 [&](const OpenRequest &r) { Open(in, r); },
                 [&](const ReadRequest &r) { Read(in, r); },
                 [&](const WriteRequest &r) { Write(in, r); },
                 [&](const FlushRequest &r) { Flush(in, r); },
                 [&](const ReleaseRequest &r) { Release(in, r); },
                 [&](const FsyncRequest &r) { Fsync(in, r); },
                 [&](const OpendirRequest &r) { Opendir(in, r); },
                 [&](const ReaddirRequest &r) { Readdir(in, r); },
                 [&](const ReaddirplusRequest &r) { Readdirplus(in, r); },
                 [&](const ReleasedirRequest &r) { Releasedir(in, r); },
                 [&](const FsyncdirRequest &r) { Fsyncdir(in, r); },
                 [&](const StatfsRequest &r) { Statfs(in, r); },
                 [&](const SetxattrRequest &r) { Setxattr(in, r); },
                 [&](const GetxattrRequest &r) { Getxattr(in, r); },
                 [&](const ListxattrRequest &r) { Listxattr(in, r); },
                 [&](const RemovexattrRequest &r) { Removexattr(in, r); },
                 [&](const AccessRequest &r) { Access(in, r); },
                 [&](const CreateRequest &r) { Create(in, r); },
                 [&](const FallocateRequest &r) { Fallocate(in, r); },
                 [&](const CopyFileRangeRequest &r) { CopyFileRange(in, r); },
                 [&](const LseekRequest &r) { Lseek(in, r); },
                 [&](const FuseIoctlRequest &r) { Ioctl(in, r); },
                 [&](const TmpfileRequest &r) { Tmpfile(in, r); },
                 [&](const UnsupportedRequest &) { Unsupported(in); },
                 [&](const StatxRequest &) { Unsupported(in); },
                 [&](const SyncfsRequest &) { Unsupported(in); },
                 [&](const GetlkRequest &) { Unsupported(in); },
                 [&](const SetlkRequest &) { Unsupported(in); },
                 [&](const PollRequest &) { Unsupported(in); },
                 [&](const InitRequest &) { NotDispatched(in); },
                 [&](const DestroyRequest &) { NotDispatched(in); },
                 [&](const InterruptRequest &) { NotDispatched(in); }},
             request.body);
}

void FuseDispatch::Destroy() {
  NoLockHeld().AssertMayWaitForDisk();
  // The cache is discarded (main.cc renames it aside), so there is nothing
  // to record, and no invariant of it to check.
  if (!fs_.CacheFailure().ok()) return;
  fs_.context().events->CheckDestroying(fs_.context(), fs_.bookkeeping());
  Request state;  // No request asks for it: SessionLoop keeps DESTROY.
  fs_.Destroy(state);
  fs_.context().events->CheckDestroyed(fs_.context(), fs_.bookkeeping());
}

}  // namespace dcfs
