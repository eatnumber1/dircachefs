// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The methods of DirCacheFS that the dispatcher calls (dcfs/fuse_dispatch.cc).
// Each keeps what it was called with (dispatch_ghost.h) and then answers in one
// of the ways that it may: it replies, or it returns an errno and has not
// replied. A FORGET's reply nothing, as the methods do.
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/clock_reading.h"
#include "bedrock/status.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/disk_wait.h"
#include "dcfs/fuse_request.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/spinup_monitor.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/init_choice.h"
#include "tools/parser_proof/dispatch_ghost.h"
#include "tools/parser_proof/io_ghost.h"

namespace bedrock {
// The time itself decides nothing in the dispatcher.
ClockReading FileClockNow() {
  if (dcfs::g_dispatch.clock_failed == 0) return absl::UnixEpoch();
  return ClockReading::Failed(dcfs::g_dispatch.clock_failed);
}
}  // namespace bedrock

namespace dcfs {

DispatchGhost g_dispatch;

namespace {

void Keep(const Call &call) {
  ++g_dispatch.calls;
  g_dispatch.call = call;
  g_dispatch.settled_before = g_dispatch.settled;
}

absl::Status Answer(FuseRequest &req) {
  if (Either("replies")) {
    g_dispatch.answer = 0;
    return req.ReplyBuf("");
  }
  absl::Status failed = AnyErrno();
  g_dispatch.answer = StatusToErrno(failed);
  return failed;
}

absl::Status KeepAndAnswer(FuseRequest &req, const Call &call) {
  Keep(call);
  return Answer(req);
}

uint64_t Number(int value) { return static_cast<uint32_t>(value); }

}  // namespace

// NOLINTBEGIN(readability-convert-member-functions-to-static): the class is
// dcfs's own, whose members these are.

absl::Status DirCacheFS::Getattr(Request &, FuseRequest &req, InodeId id) {
  return KeepAndAnswer(req, {.op = Op::kGetattr, .node = id});
}
// The first half of it, which only asks.
std::optional<EntryReply> DirCacheFS::AttrsFromCache(Request &,
                                                     InodeId id) const {
  Check(g_dispatch.owes_nothing, "asked-the-cache-too-soon");
  if (!Either("in-the-cache")) return std::nullopt;
  g_dispatch.from_cache = true;
  EntryReply entry;
  entry.nodeid = static_cast<uint64_t>(id);
  return entry;
}
absl::Status DirCacheFS::ReplyAttrsFromCache(FuseRequest &req,
                                             const EntryReply &entry) {
  return KeepAndAnswer(req, {.op = Op::kGetattr,
                             .node = static_cast<InodeId>(entry.nodeid)});
}
absl::Status DirCacheFS::Setattr(Request &, FuseRequest &req, InodeId id,
                                 const SetattrRequest &request) {
  return KeepAndAnswer(req,
                       {.op = Op::kSetattr, .node = id, .request = &request});
}
absl::Status DirCacheFS::Lookup(Request &, FuseRequest &req, InodeId parent,
                                std::string_view name) {
  return KeepAndAnswer(req,
                       {.op = Op::kLookup, .node = parent, .texts = {name}});
}
void DirCacheFS::Forget(Request &, FuseRequest &req, InodeId id,
                        uint64_t nlookup) {
  Keep({.op = Op::kForget, .node = id, .numbers = {nlookup}});
  req.ReplyNone();
}
void DirCacheFS::ForgetMulti(Request &, FuseRequest &req,
                             std::span<const ForgetOne> forgets) {
  Keep({.op = Op::kBatchForget,
        .request = forgets.data(),
        .numbers = {forgets.size()}});
  req.ReplyNone();
}
absl::Status DirCacheFS::Readlink(Request &, FuseRequest &req, InodeId id) {
  return KeepAndAnswer(req, {.op = Op::kReadlink, .node = id});
}
absl::Status DirCacheFS::Mknod(Request &, FuseRequest &req, InodeId parent,
                               std::string_view name, mode_t mode, dev_t rdev) {
  return KeepAndAnswer(req, {.op = Op::kMknod,
                             .node = parent,
                             .numbers = {mode, rdev},
                             .texts = {name}});
}
absl::Status DirCacheFS::Mkdir(Request &, FuseRequest &req, InodeId parent,
                               std::string_view name, mode_t mode) {
  return KeepAndAnswer(
      req,
      {.op = Op::kMkdir, .node = parent, .numbers = {mode}, .texts = {name}});
}
absl::Status DirCacheFS::Unlink(Request &, FuseRequest &req, InodeId parent,
                                std::string_view name) {
  return KeepAndAnswer(req,
                       {.op = Op::kUnlink, .node = parent, .texts = {name}});
}
absl::Status DirCacheFS::Rmdir(Request &, FuseRequest &req, InodeId parent,
                               std::string_view name) {
  return KeepAndAnswer(req,
                       {.op = Op::kRmdir, .node = parent, .texts = {name}});
}
absl::Status DirCacheFS::Symlink(Request &, FuseRequest &req,
                                 std::string_view link, InodeId parent,
                                 std::string_view name) {
  return KeepAndAnswer(
      req, {.op = Op::kSymlink, .node = parent, .texts = {name, link}});
}
absl::Status DirCacheFS::Rename(Request &, FuseRequest &req, InodeId parent,
                                std::string_view name, InodeId newparent,
                                std::string_view newname, unsigned int flags) {
  return KeepAndAnswer(req,
                       {.op = Op::kRename,
                        .node = parent,
                        .numbers = {static_cast<uint64_t>(newparent), flags},
                        .texts = {name, newname}});
}
absl::Status DirCacheFS::Link(Request &, FuseRequest &req, InodeId src,
                              InodeId newparent, std::string_view newname) {
  return KeepAndAnswer(req, {.op = Op::kLink,
                             .node = src,
                             .numbers = {static_cast<uint64_t>(newparent)},
                             .texts = {newname}});
}
absl::Status DirCacheFS::Open(Request &, FuseRequest &req, InodeId id,
                              const OpenRequest &request) {
  return KeepAndAnswer(req, {.op = Op::kOpen, .node = id, .request = &request});
}
absl::Status DirCacheFS::Read(Request &, FuseRequest &req, InodeId ino,
                              const ReadRequest &request) {
  return KeepAndAnswer(req,
                       {.op = Op::kRead, .node = ino, .request = &request});
}
absl::Status DirCacheFS::Write(Request &, FuseRequest &req, InodeId ino,
                               const WriteRequest &request) {
  return KeepAndAnswer(req,
                       {.op = Op::kWrite, .node = ino, .request = &request});
}
absl::Status DirCacheFS::Flush(Request &, FuseRequest &req, InodeId ino,
                               const FlushRequest &request) {
  return KeepAndAnswer(req,
                       {.op = Op::kFlush, .node = ino, .request = &request});
}
absl::Status DirCacheFS::Release(Request &, FuseRequest &req, InodeId ino,
                                 const ReleaseRequest &request) {
  return KeepAndAnswer(req,
                       {.op = Op::kRelease, .node = ino, .request = &request});
}
absl::Status DirCacheFS::Fsync(Request &, FuseRequest &req, InodeId ino,
                               const FsyncRequest &request) {
  return KeepAndAnswer(req,
                       {.op = Op::kFsync, .node = ino, .request = &request});
}
absl::Status DirCacheFS::Opendir(Request &, FuseRequest &req, InodeId id,
                                 const OpendirRequest &request) {
  return KeepAndAnswer(req,
                       {.op = Op::kOpendir, .node = id, .request = &request});
}
absl::Status DirCacheFS::Readdir(Request &, FuseRequest &req, InodeId dir,
                                 uint64_t fh, size_t size, off_t off) {
  return KeepAndAnswer(req,
                       {.op = Op::kReaddir,
                        .node = dir,
                        .numbers = {fh, size, static_cast<uint64_t>(off)}});
}
absl::Status DirCacheFS::Readdirplus(Request &, FuseRequest &req, InodeId dir,
                                     uint64_t fh, size_t size, off_t off) {
  return KeepAndAnswer(req,
                       {.op = Op::kReaddirplus,
                        .node = dir,
                        .numbers = {fh, size, static_cast<uint64_t>(off)}});
}
absl::Status DirCacheFS::Releasedir(FuseRequest &req, InodeId id,
                                    const ReleasedirRequest &request) {
  return KeepAndAnswer(
      req, {.op = Op::kReleasedir, .node = id, .request = &request});
}
absl::Status DirCacheFS::Fsyncdir(Request &, FuseRequest &req, InodeId id,
                                  const FsyncdirRequest &request) {
  return KeepAndAnswer(req,
                       {.op = Op::kFsyncdir, .node = id, .request = &request});
}
absl::Status DirCacheFS::Statfs(Request &, FuseRequest &req, InodeId id) {
  return KeepAndAnswer(req, {.op = Op::kStatfs, .node = id});
}
absl::Status DirCacheFS::Setxattr(Request &, FuseRequest &req, InodeId id,
                                  std::string_view name, std::string_view value,
                                  int flags) {
  return KeepAndAnswer(req, {.op = Op::kSetxattr,
                             .node = id,
                             .numbers = {Number(flags)},
                             .texts = {name, value}});
}
absl::Status DirCacheFS::Getxattr(Request &, FuseRequest &req, InodeId id,
                                  std::string_view name, size_t size) {
  return KeepAndAnswer(
      req,
      {.op = Op::kGetxattr, .node = id, .numbers = {size}, .texts = {name}});
}
absl::Status DirCacheFS::Listxattr(Request &, FuseRequest &req, InodeId id,
                                   size_t size) {
  return KeepAndAnswer(req,
                       {.op = Op::kListxattr, .node = id, .numbers = {size}});
}
absl::Status DirCacheFS::Removexattr(Request &, FuseRequest &req, InodeId id,
                                     std::string_view name) {
  return KeepAndAnswer(req,
                       {.op = Op::kRemovexattr, .node = id, .texts = {name}});
}
absl::Status DirCacheFS::Access(FuseRequest &req, InodeId ino, int mask) {
  return KeepAndAnswer(
      req, {.op = Op::kAccess, .node = ino, .numbers = {Number(mask)}});
}
absl::Status DirCacheFS::Create(Request &, FuseRequest &req, InodeId parent,
                                const CreateRequest &request) {
  return KeepAndAnswer(
      req, {.op = Op::kCreate, .node = parent, .request = &request});
}
absl::Status DirCacheFS::Fallocate(Request &, FuseRequest &req, InodeId id,
                                   const FallocateRequest &request) {
  return KeepAndAnswer(req,
                       {.op = Op::kFallocate, .node = id, .request = &request});
}
absl::Status DirCacheFS::CopyFileRange(Request &, FuseRequest &req,
                                       InodeId ino_in,
                                       const CopyFileRangeRequest &request) {
  return KeepAndAnswer(
      req, {.op = Op::kCopyFileRange, .node = ino_in, .request = &request});
}
absl::Status DirCacheFS::Lseek(Request &, FuseRequest &req, InodeId ino,
                               const LseekRequest &request) {
  return KeepAndAnswer(req,
                       {.op = Op::kLseek, .node = ino, .request = &request});
}
absl::Status DirCacheFS::Ioctl(Request &, FuseRequest &req, InodeId id,
                               unsigned int cmd, uint64_t arg,
                               unsigned int flags, std::string_view in,
                               size_t out_size) {
  return KeepAndAnswer(req, {.op = Op::kIoctl,
                             .node = id,
                             .numbers = {cmd, arg, flags, out_size},
                             .texts = {in}});
}
absl::Status DirCacheFS::Tmpfile(Request &, FuseRequest &req, InodeId parent,
                                 const TmpfileRequest &request) {
  return KeepAndAnswer(
      req, {.op = Op::kTmpfile, .node = parent, .request = &request});
}

absl::Status DirCacheFS::SyncNow(Request &) {
  ++g_dispatch.syncs;
  if (Either("synced")) return absl::OkStatus();
  absl::Status failed = AnyErrno();
  g_dispatch.answer = StatusToErrno(failed);
  return failed;
}

bool DirCacheFS::IsUnnamedTmpfile(InodeId) const { return g_dispatch.unnamed; }

// What stands before a method, as the harness has it.
bool DirCacheFS::OwesNothingFor(const ProtocolRequest &) const {
  return g_dispatch.owes_nothing;
}
std::optional<std::string> DirCacheFS::MountpointOf(
    const ProtocolRequest &) const {
  if (!g_dispatch.mountpoint) return std::nullopt;
  return std::string("m");
}
std::optional<absl::Status> DirCacheFS::TakeFailedMake(
    const FuseRequest &, const ProtocolRequest &) {
  if (g_dispatch.failed_make == 0) return std::nullopt;
  return ErrnoToStatus(g_dispatch.failed_make, "");
}
absl::Status DirCacheFS::FollowOverflowIdsOfIdmappedSource() {
  if (g_dispatch.not_followed == 0) return absl::OkStatus();
  return ErrnoToStatus(g_dispatch.not_followed, "");
}
absl::Status DirCacheFS::ServeMountpoint(Request &, FuseRequest &req,
                                         const ProtocolRequest &,
                                         std::string_view,
                                         DiskRef<absl::Status()> handler) {
  Check(g_dispatch.mountpoint, "served-as-a-mountpoint");
  ++g_dispatch.served_there;
  if (Either("as-any-other")) return handler();
  g_dispatch.answered_there = true;
  return Answer(req);
}
// What the dispatcher does beside a request: no part of the proof.
absl::StatusOr<InitChoice> DirCacheFS::Init(const InitOffer &) {
  Check(false, "init");
  return AnyErrno();
}
void DirCacheFS::Destroy(Request &) { Check(false, "destroy"); }
bool DirCacheFS::RunDueSyncPoint(Request &) {
  Check(false, "after-a-request");
  return false;
}

// Whether a line that comes once a minute at most is due.
// NOLINTNEXTLINE(misc-use-internal-linkage): the linker resolves the name.
bool LineIsDue(void *absl_nonnull, double) __asm__(
    "_ZN4absl12lts_2026081712log_internal17LogEveryNSecState9ShouldLogEd");
bool LineIsDue(void *absl_nonnull, double) { return Either("due"); }
// The text of an error, by which nothing decides.
// NOLINTNEXTLINE(misc-use-internal-linkage): the linker resolves the name.
void AppendNothing(std::string *absl_nonnull, const absl::AlphaNum &) __asm__(
    "_ZN4absl12lts_202608179StrAppendEPNSt3__112basic_stringIcNS1_"
    "11char_traitsIcEENS1_9allocatorIcEEEERKNS0_8AlphaNumE");
void AppendNothing(std::string *absl_nonnull, const absl::AlphaNum &) {}

void DirCacheFS::LookAtSides(Request &, const ProtocolRequest &) {
  ++g_dispatch.looks;
}
bool DirCacheFS::HasReinstated() const { return g_dispatch.reinstated; }
bool DirCacheFS::SettleReinstated(Request &) {
  ++g_dispatch.settled;
  return !g_dispatch.unsettled;
}
void DirCacheFS::ReconcileUnmarked() { ++g_dispatch.reconciled; }

void SpinupMonitor::Begins(ClockReading) { ++g_dispatch.spinups_begun; }
void SpinupMonitor::Answered(const ProtocolRequest &request, bool, bool,
                             int errnum, ClockReading) {
  ++g_dispatch.spinups_answered;
  g_dispatch.spinups_request = request;
  g_dispatch.spinups_errnum = errnum;
}
SpinupMonitor::Report SpinupMonitor::ReportAt(absl::Time) {
  Check(g_dispatch.spinups_begun == 1, "disks-not-looked-at");
  ++g_dispatch.reports;
  return {};
}

// NOLINTEND(readability-convert-member-functions-to-static)

}  // namespace dcfs
