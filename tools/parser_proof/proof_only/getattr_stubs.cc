// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proof of a whole GETATTR (harness_getattr.cc): the
// metadata cache, the backing filesystem and the reply. Each stub is the
// contract of the function that it is linked over: it checks what it is asked
// for, fails if the ghost (getattr_ghost.h) says so, and else answers of the
// ghost's object. That RefreshAttrs keeps its contract is proved beside
// (harness_refresh_attrs.cc, of the same read by descriptor).
#include <bits/types/struct_iovec.h>
#include <linux/stat.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/written_files.h"
#include "fusewire/fuse_request.h"
#include "fusewire/fuse_wire.h"
#include "tools/parser_proof/getattr_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"
#include "tools/parser_proof/xattr_read_ghost.h"
#include "tools/parser_proof/xattr_request_ghost.h"

namespace dcfs {

GetattrGhost g_getattr;

namespace {

bool Fails(GetattrStep step) { return g_getattr.failing == step; }

// The errno of a call of the backing filesystem's.
absl::Status Refusal() { return ErrnoToStatus(g_getattr.error, ""); }

absl::Time TimeOf(const GhostTime &time) {
  return absl::FromUnixSeconds(time.seconds) +
         absl::Nanoseconds(time.nanoseconds);
}

struct statx_timestamp Timestamp(const GhostTime &time) {
  return {.tv_sec = time.seconds,
          .tv_nsec = static_cast<uint32_t>(time.nanoseconds),
          .__reserved = 0};
}

struct statx TheStatx() {
  const GhostAttrs &now = g_getattr.now;
  struct statx stx = {};
  stx.stx_mask = STATX_BASIC_STATS;
  stx.stx_mode = static_cast<uint16_t>(now.mode);
  stx.stx_nlink = static_cast<uint32_t>(now.links);
  stx.stx_uid = static_cast<uint32_t>(now.owner);
  stx.stx_gid = static_cast<uint32_t>(now.group);
  stx.stx_size = static_cast<uint64_t>(now.size);
  stx.stx_blocks = static_cast<uint64_t>(now.blocks);
  stx.stx_blksize = static_cast<uint32_t>(now.block_size);
  stx.stx_rdev_major = static_cast<uint32_t>(now.major);
  stx.stx_rdev_minor = static_cast<uint32_t>(now.minor);
  stx.stx_atime = Timestamp(now.atime);
  stx.stx_mtime = Timestamp(now.mtime);
  stx.stx_ctime = Timestamp(now.ctime);
  return stx;
}

// Before each read of the backing filesystem.
void Reads(InodeId id, ReadBy by) {
  Check(id == kRequestInode, "read-of-another");
  Check(!g_getattr.known || by == ReadBy::kRemovedFd, "read-though-known");
  Check(g_getattr.replies == 0, "read-after-the-reply");
  ++g_getattr.reads;
  g_getattr.read_by = by;
}

// (Raw: an error has a value here too.)
using RawStatx = Raw<struct statx>;
RawStatx Answers() {
  bool fails = Fails(GetattrStep::kRead);
  return {fails ? Inlined(Refusal()) : Inlined(absl::StatusCode::kOk),
          TheStatx()};
}

CachedAttr RowOf(const GetattrGhost &object) {
  const GhostAttrs &row = object.row;
  CachedAttr attr;
  attr.valid = object.known;
  attr.st = {.st_ino = object.number,
             .st_mode = static_cast<mode_t>(row.mode),
             .st_nlink = row.links,
             .st_uid = static_cast<uid_t>(row.owner),
             .st_gid = static_cast<gid_t>(row.group),
             .st_rdev = makedev(static_cast<uint32_t>(row.major),
                                static_cast<uint32_t>(row.minor)),
             .st_size = row.size,
             .st_blocks = row.blocks,
             .st_blksize = row.block_size};
  attr.btime = absl::UnixEpoch();
  attr.times = StatxTimeSet{.atime = TimeOf(row.atime),
                            .mtime = TimeOf(row.mtime),
                            .ctime = TimeOf(row.ctime)};
  return attr;
}

// dcfs's tables: the object's record as a removed one, and its open file, which
// begins with its FileDescriptor (the rest zero: no registration, no writer).
constexpr size_t kRestOfBackingFile = 124;
struct {
  InodeId id = kRequestInode;
  CachedAttr row;
  int fd = kRequestRemovedFd;
  uint32_t named = 0;
} g_removed_record;
struct {
  InodeId id = kRequestInode;
  int fd = kRequestOpenFd;
  char rest[kRestOfBackingFile] = {};
} g_open_file;
int g_held_fd = kGetattrHeldFd;
constexpr signed char kFull = 1;

// The kernel's side, which no reply here reaches.
class Unwritten final : public ReplySink {
 public:
  absl::Status Write(std::span<const struct iovec>) override {
    Check(false, "written");
    return absl::OkStatus();
  }
};

}  // namespace

ReplySink &NoSink() {
  static absl::NoDestructor<Unwritten> sink;
  return *sink;
}

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

// A find in dcfs's tables answers from the ghost: their hash is not run.
// (Found is an iterator of absl's table as it lies in memory: the control
// byte, whose sign says full, and the slot.)
struct Found {
  const signed char *absl_nullable control;
  void *absl_nullable slot;
};
Found FindRemoved(const void *absl_nonnull, const InodeId &id) __asm__(
    "_ZN4absl12lts_2026081718container_internal12raw_hash_setINS1_17"
    "FlatHashMapPolicyIlN4dcfs11RemovedFileEEEJEE4findIlEENS7_8"
    "iteratorERKl");
Found FindRemoved(const void *absl_nonnull, const InodeId &id) {
  if (id != kRequestInode || !g_getattr.removed) return {};
  g_removed_record.row = RowOf(g_getattr);
  return {.control = &kFull, .slot = &g_removed_record};
}
Found FindOpen(const void *absl_nonnull, const InodeId &id) __asm__(
    "_ZN4absl12lts_2026081718container_internal12raw_hash_setINS1_17"
    "FlatHashMapPolicyIlN4dcfs11BackingFileEEEJEE4findIlEENS7_8"
    "iteratorERKl");
Found FindOpen(const void *absl_nonnull, const InodeId &id) {
  if (id != kRequestInode || !g_getattr.open) return {};
  return {.control = &kFull, .slot = &g_open_file};
}

using RawAttr = Raw<CachedAttr>;
RawAttr TheRow(Context &,
               InodeId id) __asm__("_ZN4dcfs7GetAttrERNS_7ContextEl");
RawAttr TheRow(Context &, InodeId id) {
  Check(id == kRequestInode && !g_getattr.removed, "row-of-another");
  bool again = g_getattr.reads > 0;
  CachedAttr attr = RowOf(g_getattr);
  uintptr_t status = Inlined(absl::StatusCode::kOk);
  if (Fails(again ? GetattrStep::kRowGoneMeanwhile : GetattrStep::kNoRow)) {
    status = Inlined(absl::StatusCode::kNotFound);
  }
  if (Fails(again ? GetattrStep::kRowMeanwhile : GetattrStep::kRow)) {
    status = Inlined(kCannot);
  }
  return {status, attr};
}

RawStatx StatOfFd(Context &, const FileDescriptor &fd) __asm__(
    "_ZN4dcfs6StatFdERNS_7ContextERKN7bedrock14FileDescriptorE");
RawStatx StatOfFd(Context &, const FileDescriptor &fd) {
  Check(g_getattr.removed && NumberOf(fd) == kRequestRemovedFd, "descriptor");
  Reads(kRequestInode, ReadBy::kRemovedFd);
  return Answers();
}

RawStatx AttrsFromFd(Context &, InodeId id, const FileDescriptor &fd) __asm__(
    "_ZN4dcfs15ReadAttrsFromFdERNS_7ContextElRKN7bedrock14FileDescriptorE");
RawStatx AttrsFromFd(Context &, InodeId id, const FileDescriptor &fd) {
  bool open = NumberOf(fd) == kRequestOpenFd;
  Check(open || NumberOf(fd) == kGetattrHeldFd, "descriptor");
  Reads(id, open ? ReadBy::kOpenFd : ReadBy::kHeldFd);
  return Answers();
}

RawStatx StatOfNode(Context &,
                    InodeId id) __asm__("_ZN4dcfs8StatNodeERNS_7ContextEl");
RawStatx StatOfNode(Context &, InodeId id) {
  Reads(id, ReadBy::kHandle);
  return Answers();
}

// As it is (time_convert.cc), but for its error's text, whose formatting crux
// does not follow.
using RawTime = Raw<absl::Time>;
RawTime AsATime(const struct timespec &time) __asm__(
    "_ZN4dcfs12FromTimespecERK8timespec");
RawTime AsATime(const struct timespec &time) {
  bool is_one =
      time.tv_nsec >= 0 && absl::Nanoseconds(time.tv_nsec) < absl::Seconds(1);
  return {Inlined(is_one ? absl::StatusCode::kOk
                         : absl::StatusCode::kInvalidArgument),
          absl::FromUnixSeconds(time.tv_sec) + absl::Nanoseconds(time.tv_nsec)};
}

// What a boundary's stub answers is its own (DirCacheFS::StubEntry).
using RawEntry = Raw<EntryReply>;
RawEntry EntryOfStub(void *absl_nonnull,
                     InodeId id) __asm__("_ZN4dcfs10DirCacheFS9StubEntryEl");
RawEntry EntryOfStub(void *absl_nonnull, InodeId id) {
  Check(IsStub(id), "a-stub-of-no-stub");
  EntryReply entry{};
  const GhostAttrs &now = g_getattr.now;
  entry.attr.st_ino = g_getattr.number;
  entry.attr.st_mode = static_cast<mode_t>(now.mode);
  entry.attr.st_uid = static_cast<uid_t>(now.owner);
  entry.attr.st_gid = static_cast<gid_t>(now.group);
  entry.attr.st_nlink = now.links;
  entry.attr.st_size = now.size;
  entry.attr_timeout = absl::ZeroDuration();
  bool fails = Fails(GetattrStep::kStub);
  return {fails ? Inlined(Refusal()) : Inlined(absl::StatusCode::kOk), entry};
}

bool OwnerMayDiffer(const void *absl_nonnull, const CachedAttr &attr) __asm__(
    "_ZNK4dcfs10DirCacheFS21OwnerMayShowOtherwiseERKNS_10CachedAttrE");
bool OwnerMayDiffer(const void *absl_nonnull, const CachedAttr &attr) {
  const GhostAttrs &told = g_getattr.reads > 0 ? g_getattr.now : g_getattr.row;
  Check(attr.st.st_uid == told.owner && attr.st.st_gid == told.group,
        "another-owner-judged");
  return g_getattr.owner_may_differ;
}
// NOLINTEND(misc-use-internal-linkage)

absl::Status RefreshAttrs(Context &, InodeId id,
                          struct statx *absl_nullable fetched) {
  Reads(id, ReadBy::kFill);
  if (Fails(GetattrStep::kRead)) return Refusal();
  Check(fetched != nullptr, "not-asked-what-was-read");
  *fetched = TheStatx();
  if (Fails(GetattrStep::kRecord)) return Cannot();
  return absl::OkStatus();
}
absl::Status RefreshAttrsFromFd(Context &, InodeId, const FileDescriptor &,
                                struct statx *absl_nullable) {
  Check(false, "an-open-file-filled");
  return absl::OkStatus();
}

bool MayStoreUnseen(const Context &, InodeId id, mode_t) {
  Check(id == kRequestInode, "asked-of-another");
  return g_getattr.stored_unseen;
}
bool IsSuspect(const Context &, InodeId id) {
  Check(id == kRequestInode, "asked-of-another");
  return g_getattr.suspect;
}
absl::StatusOr<bool> KnownOutside(Context &, InodeId id) {
  Check(id == kRequestInode, "asked-of-another");
  if (Fails(GetattrStep::kOutside)) return Cannot();
  return g_getattr.outside;
}

void AnswerUnrecorded(Context &, InodeId id, std::string_view,
                      const absl::Status &recorded) {
  Check(id == kRequestInode, "asked-of-another");
  Check(recorded.ok() == !Fails(GetattrStep::kRecord), "recorded-otherwise");
  g_getattr.noted = !recorded.ok();
}

// What is logged is no part of the proof.
bool MayWarnUncached(Context &) { return Either("may-warn"); }
// NOLINTNEXTLINE(modernize-use-string-view): the type that its symbol returns
std::string FormatRawTimes(const RawTimes &) { return {}; }

// NOLINTBEGIN(readability-convert-member-functions-to-static): each class is
// dcfs's own, whose member it is.
absl::optional_ref<const FileDescriptor> WrittenFiles::HeldOf(
    int64_t id) const {
  if (id != kRequestInode || !g_getattr.held) return std::nullopt;
  return *reinterpret_cast<const FileDescriptor *>(&g_held_fd);
}

absl::Status FuseRequest::ReplyAttr(const struct stat &attr,
                                    absl::Duration attr_timeout) {
  Check(g_getattr.replies == 0, "a-second-reply");
  ++g_getattr.replies;
  g_getattr.told = attr;
  g_getattr.told_for_no_time = attr_timeout == absl::ZeroDuration();
  g_getattr.told_for_ever = attr_timeout == absl::InfiniteDuration();
  if (Fails(GetattrStep::kReply)) return Refusal();
  return absl::OkStatus();
}
// NOLINTEND(readability-convert-member-functions-to-static)

}  // namespace dcfs
