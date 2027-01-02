// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proofs of a whole READLINK, STATFS, OPENDIR and
// FSYNCDIR (harness_read_request.cc), beside xattr_read_stubs.cc and
// xattr_request_stubs.cc. Each stub is the contract of the function that it is
// linked over: it checks what it is asked for, fails if the ghost
// (read_request_ghost.h) says so, and else answers of the ghost's object.
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/fuse_request.h"
#include "dcfs/interruption_point.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/periodic_sync.h"
#include "fusewire/fuse_wire.h"
#include "ringwork/co.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"
#include "tools/parser_proof/read_request_ghost.h"
#include "tools/parser_proof/xattr_ghost.h"
#include "tools/parser_proof/xattr_read_ghost.h"
#include "tools/parser_proof/xattr_request_ghost.h"

namespace dcfs {

ReadRequestGhost g_own;

namespace {

bool Fails(OwnStep step) { return g_own.failing == step; }

// Before each call for an object that has a row, and for a removed one.
void CheckHasARow(InodeId id) {
  Check(id == kRequestInode && !g_request.removed, "asked-of-another");
}
void CheckRemoved(const FileDescriptor &fd) {
  Check(g_request.removed && NumberOf(fd) == kRequestRemovedFd, "descriptor");
}

absl::StatusOr<std::string> TheTarget() {
  if (Fails(OwnStep::kReadTarget)) return TheError();
  return std::string(g_own.target.value.view());
}

absl::Status Syncs(bool datasync) {
  Check(datasync == g_own.datasync, "datasync");
  Check(g_own.durables == 0, "durable-before-the-sync");
  ++g_own.syncs;
  if (Fails(OwnStep::kSync)) return TheError();
  return absl::OkStatus();
}

absl::Status Replies() {
  Check(g_request.replies == 0, "a-second-reply");
  ++g_request.replies;
  if (g_request.failing == Step::kReply) return TheError();
  return absl::OkStatus();
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names. The
// members of DirCacheFS (`void *`) that this proof leaves out.

// (Raw: an error has a value here too.)
using RawReplyAttr = Raw<ReplyAttr>;
RawReplyAttr
Fresh(void *absl_nonnull, Request &, InodeId, const ReplyAttr &, std::optional<InterruptionPoint>) __asm__(
    "_ZN4dcfs10DirCacheFS9FreshAttrERNS_7RequestElNS_9ReplyAttrENSt3__18opti"
    "onalINS_17InterruptionPointEEE");
RawReplyAttr Fresh(void *absl_nonnull, Request &, InodeId id,
                   const ReplyAttr &current,
                   std::optional<InterruptionPoint> point) {
  Check(id == kRequestInode, "asked-of-another");
  Check(!point.has_value(), "looks-for-an-interrupt");
  bool known = current.attr.valid;
  bool fails = !known && Fails(OwnStep::kReadAttributes);
  ReplyAttr now = current;
  if (!known) {
    // As the object is now. The row may be known since, or not (as while dcfs
    // holds the object open).
    g_own.attributes_filled = Either("filled");
    now.attr.valid = g_own.attributes_filled;
    now.attr.st.st_mode = g_request.mode;
    now.attr.st.st_uid = g_request.owner;
    now.attr.st.st_gid = g_request.group;
  }
  return {fails ? Inlined(TheError()) : Inlined(absl::StatusCode::kOk), now};
}

// The same, where it may wait: READLINK's own proof has others meanwhile.
co::Co<absl::StatusOr<ReplyAttr>> DirCacheFS::ReadAttr(Request &request,
                                                       InodeId id,
                                                       ReplyAttr current) {
  Check(!current.attr.valid, "read-though-known");
  co_return FreshAttr(request, id, current);
}

// (That no time could be stamped is told nobody.)
bool Stamps(void *absl_nonnull, Request &, InodeId id, int reads) __asm__(
    "_ZN4dcfs10DirCacheFS10StampAtimeERNS_7RequestElNS0_11SourceReadsE");
bool Stamps(void *absl_nonnull, Request &, InodeId id, int) {
  CheckHasARow(id);
  ++g_own.stamps;
  return Either("the-source-answers");
}

// The clock of a line that is logged once a minute.
bool ShouldLog(void *absl_nonnull, double) __asm__(
    "_ZN4absl12lts_2026081712log_internal17LogEveryNSecState9ShouldLogEd");
bool ShouldLog(void *absl_nonnull, double) { return Either("a-minute-later"); }
// (Of the int: the mask that is asked for.)
void *absl_nonnull LogsAnInt(void *absl_nonnull message, const int &) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessagelsIiEERS2_RKT_");
void *absl_nonnull LogsAnInt(void *absl_nonnull message, const int &) {
  return message;
}
// NOLINTEND(misc-use-internal-linkage)

co::Co<absl::StatusOr<struct statvfs>> StatFilesystem(Context &, Request &) {
  if (Fails(OwnStep::kStatFilesystem)) co_return TheError();
  struct statvfs size = {};
  size.f_blocks = g_own.blocks;
  co_return size;
}

absl::StatusOr<CachedTarget> CachedReadlink(Context &, InodeId id) {
  CheckHasARow(id);
  if (Fails(OwnStep::kKnownTarget)) return Cannot();
  if (!g_own.target_known) {
    return absl::Status(absl::StatusCode::kNotFound, "");
  }
  return CachedTarget{.target = std::string(g_own.target.value.view()),
                      .times = std::nullopt};
}

absl::StatusOr<SymlinkQuestion> BeginReadSymlink(Context &, Request &,
                                                 InodeId id) {
  CheckHasARow(id);
  Check(!g_own.target_known, "read-though-known");
  if (Fails(OwnStep::kReadTarget) && Either("before-the-calls")) {
    return TheError();
  }
  return SymlinkQuestion{.id = id, .snapshot = {}, .row = {}};
}
co::Co<SymlinkAnswer> AskSymlink(Context &, const SymlinkQuestion &question) {
  CheckHasARow(question.id);
  g_read.read = true;
  co_return SymlinkAnswer{
      .reached = absl::Status(absl::StatusCode::kUnknown, ""),
      .target = TheTarget()};
}
// (An error of this one is told as one of the second.)
// NOLINTBEGIN(performance-unnecessary-value-param): the product's signature
absl::StatusOr<std::string> EndReadSymlink(Context &, Request &,
                                           SymlinkQuestion question,
                                           SymlinkAnswer answer) {
  CheckHasARow(question.id);
  return std::move(answer.target);
}
// NOLINTEND(performance-unnecessary-value-param)

co::Co<absl::StatusOr<std::string>> ReadSymlinkFd(Context &, Request &,
                                                  const FileDescriptor &fd) {
  CheckRemoved(fd);
  co_return TheTarget();
}

absl::StatusOr<bool> FillSymlink(Context &, CacheFill snapshot, InodeId id,
                                 std::string_view target) {
  CheckHasARow(id);
  Check(g_read.read, "recorded-unread");
  Check(snapshot.seq == kReadSnapshot, "recorded-without-the-snapshot");
  Check(target == g_own.target.value.view(), "recorded-as-read");
  g_own.recorded = true;
  if (Fails(OwnStep::kRecordTarget)) return Cannot();
  return true;
}

absl::Status FsyncDir(Context &, Request &, InodeId id, bool datasync) {
  CheckHasARow(id);
  return Syncs(datasync);
}
absl::Status FsyncDirFd(const FileDescriptor &fd, bool datasync) {
  CheckRemoved(fd);
  return Syncs(datasync);
}

bool FsyncTellsOnce(const Context &, mode_t mode) {
  Check(S_ISDIR(mode), "tells-once-of-no-directory");
  return g_own.tells_once;
}

absl::Status MarkSyncFailed(Context &, InodeId id, int error) {
  CheckHasARow(id);
  Check(Fails(OwnStep::kSync) && error == g_request.error, "marked-with");
  ++g_own.marks;
  if (Either("mark")) return Cannot();
  return absl::OkStatus();
}

uint64_t SampleWriteError(const Context &, InodeId id) {
  Check(id == kRequestInode, "asked-of-another");
  return kSeenWriteErrors;
}

int TellWriteError(Context &, InodeId id, uint64_t &seen) {
  CheckHasARow(id);
  Check(seen == kSeenWriteErrors, "told-from-elsewhere");
  Check(g_own.syncs == 1, "told-before-the-sync");
  return g_own.untold;
}

absl::Status MakeCacheDurable(Context &) {
  Check(g_own.syncs == 1 && !Fails(OwnStep::kSync), "durable-too-early");
  Check(g_request.replies == 0, "durable-after-the-reply");
  ++g_own.durables;
  if (Fails(OwnStep::kMakeDurable)) return Cannot();
  return absl::OkStatus();
}

// NOLINTBEGIN(readability-convert-member-functions-to-static): members of a
// class of dcfs's own.
absl::Status FuseRequest::ReplyReadlink(std::string_view target) {
  g_own.told_target = target == g_own.target.value.view();
  return Replies();
}
absl::Status FuseRequest::ReplyStatfs(const struct statvfs &stbuf) {
  g_own.told_size = stbuf.f_blocks == g_own.blocks;
  return Replies();
}
absl::Status FuseRequest::ReplyOpen(const OpenReply &open) {
  Check(!open.backing_id.has_value(), "a-directory-passed-through");
  Check(!open.keep_listing, "a-kept-listing");
  g_own.opened = true;
  g_own.handle = open.fh;
  return Replies();
}
// NOLINTEND(readability-convert-member-functions-to-static)

}  // namespace dcfs
