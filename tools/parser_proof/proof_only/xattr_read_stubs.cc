// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proofs of a whole GETXATTR and
// LISTXATTR (harness_xattr_get_request.cc, harness_xattr_list_request.cc),
// beside xattr_request_stubs.cc: what the cache knows of an xattr, the reads of
// the backing filesystem, the server's decision and the reply. Each stub is the
// contract of the function that it is linked over: it checks what it is asked
// for, fails if the ghost (xattr_read_ghost.h) says so, and else answers of the
// ghost's object. That RefreshXattr and ReadXattrSized keep theirs is proved
// beside (harness_xattr_refresh.cc, harness_xattr_sized.cc).
#include <bits/types/struct_iovec.h>
#include <sys/types.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "bedrock/clock_reading.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/file_clock.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "fusewire/fuse_request.h"
#include "ringwork/co.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/xattr_ghost.h"
#include "tools/parser_proof/xattr_read_ghost.h"
#include "tools/parser_proof/xattr_request_ghost.h"

namespace bedrock {

// (Asked before a failed record is logged.)
ClockReading FileClockNow() { return absl::UnixEpoch(); }

}  // namespace bedrock

namespace dcfs {

XattrReadGhost g_read;

using FdRef = absl::optional_ref<const FileDescriptor>;

namespace {

class Unwritten final : public ReplySink {
 public:
  absl::Status Write(std::span<const struct iovec>) override {
    Check(false, "written");
    return absl::OkStatus();
  }
};

bool Fails(ReadStep step) { return g_read.failing == step; }

// Of a failure that the caller is told.
absl::Status Told(absl::Status status) {
  g_read.failed = true;
  return status;
}

// getxattr(2)'s own answer.
absl::Status Refused(int errnum) {
  g_read.refused = true;
  return ErrnoToStatus(errnum, "");
}

// Before each question to the database: a removed object has no row, and a
// stub no xattrs.
void CheckMayAskTheCache(InodeId id) {
  Check(id == kRequestInode, "statement-of-another");
  Check(!g_request.removed, "statement-of-a-removed-object");
}

// Before each read of an object that has a row.
void CheckMayRead(InodeId id, FdRef open_fd) {
  Check(id == kRequestInode && !g_request.removed, "read-of-another");
  Check(open_fd.has_value() == g_request.open, "descriptor");
}
void CheckRemoved(const FileDescriptor &fd) {
  Check(g_request.removed && NumberOf(fd) == kRequestRemovedFd, "descriptor");
}

void CheckTheCaller(const Credentials &caller) {
  Check(caller.uid == g_request.caller, "read-as-another");
}

// `xattr` as one call reads it.
absl::StatusOr<std::optional<XattrBytes>> ReadOnce(const StoredXattr &xattr,
                                                   Room room) {
  if (Fails(ReadStep::kReadValue)) return Told(TheError());
  if (xattr.gone != 0) return std::nullopt;
  size_t length = xattr.value.length;
  if (room == Room::kNone) return XattrBytes{.length = length};
  if (room == Room::kTooLittle) return Refused(ERANGE);
  return XattrBytes{.length = length, .bytes = std::string(xattr.value.view())};
}

// The ACL. That it cannot be read is told only to one who asks for it.
absl::StatusOr<std::optional<std::string>> TheAcl() {
  if (Fails(ReadStep::kReadAcl)) {
    return g_request.name == kAccessAcl ? Told(TheError()) : TheError();
  }
  if (g_read.acl.gone != 0) return std::nullopt;
  return std::string(g_read.acl.value.view());
}

bool IsTheAcl(std::string_view acl) {
  return g_read.acl.gone == 0 && acl == g_read.acl.value.view();
}

}  // namespace

ReplySink &NoSink() {
  static absl::NoDestructor<Unwritten> sink;
  return *sink;
}

// NOLINTNEXTLINE(misc-use-internal-linkage): the linker resolves the name.
RawBoolOr IsOutside(Context &, InodeId id) __asm__(
    "_ZN4dcfs12KnownOutsideERNS_7ContextEl");
RawBoolOr IsOutside(Context &, InodeId id) {
  Check(id == kRequestInode, "statement-of-another");
  bool fails = Fails(ReadStep::kKnownOutside);
  return {Inlined(fails ? kCannot : absl::StatusCode::kOk),
          g_read.known_outside};
}

absl::StatusOr<std::optional<std::string>> GetXattr(Context &, InodeId id,
                                                    std::string_view name) {
  CheckMayAskTheCache(id);
  Check(!g_request.derived, "cache-asked-of-a-derived-xattr");
  bool is_asked = name == g_request.name;
  Check(is_asked || name == kAccessAcl, "statement-of-another-xattr");
  const StoredXattr &xattr = is_asked ? g_read.xattr : g_read.acl;
  if (Fails(is_asked ? ReadStep::kKnownValue : ReadStep::kKnownAcl)) {
    return is_asked ? Told(Cannot()) : Cannot();
  }
  if (!(is_asked ? g_read.known : g_read.acl_known)) return std::nullopt;
  if (xattr.gone != 0) return absl::Status(absl::StatusCode::kNotFound, "");
  return std::string(xattr.value.view());
}

// The whole value, or the answer to the caller's own request.
co::Co<absl::StatusOr<std::optional<XattrBytes>>> ResolveXattrForClient(
    Context &, Request &, InodeId id, std::string_view name, size_t size,
    FdRef open_fd) {
  CheckMayRead(id, open_fd);
  Check(name == g_request.name && size == g_read.size, "read-of-another");
  Check(!g_read.known, "read-though-known");
  co_return ReadOnce(g_read.xattr, g_read.raced ? g_read.room : Room::kEnough);
}

co::Co<absl::StatusOr<std::optional<XattrBytes>>> ReadXattrFdSized(
    Context &, Request &, const FileDescriptor &fd, std::string_view name,
    size_t size) {
  CheckRemoved(fd);
  Check(name == g_request.name && size == g_read.size, "read-of-another");
  co_return ReadOnce(g_read.xattr, g_read.room);
}

co::Co<absl::StatusOr<XattrBytes>> ReadDerivedXattr(Context &, Request &,
                                                    const Credentials &caller,
                                                    InodeId id,
                                                    std::string_view name,
                                                    size_t size, FdRef fd) {
  Check(id == kRequestInode && name == g_request.name && size == g_read.size,
        "read-of-another");
  CheckTheCaller(caller);
  Check(g_request.derived, "read-as-derived");
  Check(fd.has_value() == (g_request.open || g_request.removed), "descriptor");
  if (fd.has_value()) {
    int number = g_request.removed ? kRequestRemovedFd : kRequestOpenFd;
    Check(NumberOf(*fd) == number, "descriptor");
  }
  absl::StatusOr<std::optional<XattrBytes>> read =
      ReadOnce(g_read.xattr, g_read.room);
  if (!read.ok()) co_return read.status();
  if (!read->has_value()) co_return Refused(ENODATA);
  co_return **std::move(read);
}

co::Co<absl::StatusOr<std::optional<std::string>>> RefreshXattr(
    Context &, Request &, InodeId id, std::string_view name, FdRef open_fd) {
  CheckMayRead(id, open_fd);
  Check(name == kAccessAcl, "read-of-another");
  Check(!g_read.acl_known || g_read.acl.gone != 0, "read-though-known");
  co_return TheAcl();
}

absl::StatusOr<std::string> ReadAclFd(const FileDescriptor &fd) {
  CheckRemoved(fd);
  absl::StatusOr<std::optional<std::string>> acl = TheAcl();
  if (!acl.ok()) return acl.status();
  if (!acl->has_value()) return std::string();
  return **std::move(acl);
}

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names. What
// dcfs says for the server, declared in dcfs/nfs4_acl.h.
bool SaysAll(std::string_view posix, mode_t mode) __asm__(
    "_ZN4dcfs11ModeSaysAllENSt3__117basic_string_viewIcNS0_11char_"
    "traitsIcEEEEj");
bool SaysAll(std::string_view posix, mode_t mode) {
  Check(mode == g_request.mode, "another-mode");
  if (posix.empty()) return true;
  Check(IsTheAcl(posix), "another-acl");
  return g_read.mode_says_all;
}
bool SurelyLetsRead(uid_t uid, uid_t owner, mode_t mode, std::string_view posix) __asm__(
    "_ZN4dcfs20ServerSurelyLetsReadEjjjNSt3__117basic_string_viewIcNS0_11char_"
    "traitsIcEEEE");
bool SurelyLetsRead(uid_t uid, uid_t owner, mode_t mode,
                    std::string_view posix) {
  Check(uid == g_request.caller && owner == g_request.owner &&
            mode == g_request.mode,
        "decided-of-another");
  if (posix.empty()) return g_read.sure_by_mode;
  Check(IsTheAcl(posix), "another-acl");
  return g_read.sure_by_acl;
}
// NOLINTEND(misc-use-internal-linkage)

absl::StatusOr<std::optional<std::vector<std::string>>> ListXattrs(Context &,
                                                                   InodeId id) {
  CheckMayAskTheCache(id);
  if (Fails(ReadStep::kKnownValue)) return Told(Cannot());
  if (!g_read.known) return std::nullopt;
  std::vector<std::string> names;
  names.reserve(g_read.listed_count);
  for (size_t i = 0; i < g_read.listed_count; ++i) {
    names.emplace_back(g_read.listed[i]);
  }
  return names;
}

namespace {

// The name that a listing has at `i`: they come in no order.
std::string_view ListedAt(size_t i) {
  return g_read.listed[g_read.listed_count - 1 - i];
}

// The list as one call by `caller` with the caller's room reads it.
absl::StatusOr<XattrBytes> ListOnce(const Credentials &caller, size_t size) {
  CheckTheCaller(caller);
  Check(size == g_read.size, "read-of-another");
  if (Fails(ReadStep::kReadValue)) return Told(TheError());
  // (The backing filesystem's own answer to who asks.)
  g_read.let_in = true;
  size_t length = g_read.right.size();
  if (g_read.room == Room::kNone) return XattrBytes{.length = length};
  if (g_read.room == Room::kTooLittle) return Refused(ERANGE);
  return XattrBytes{.length = length, .bytes = std::string(g_read.right)};
}

}  // namespace

FillSnapshot BeginFill(const Context &) {
  Check(!g_read.read, "snapshot-after-the-read");
  return {.seq = kReadSnapshot};
}
co::Co<absl::StatusOr<std::vector<std::pair<std::string, std::string>>>>
ReadXattrs(Context &, Request &, InodeId id) {
  Check(id == kRequestInode && !g_request.removed, "read-of-another");
  Check(!g_read.known, "read-though-known");
  g_read.read = true;
  if (g_read.unread) co_return TheError();
  std::vector<std::pair<std::string, std::string>> xattrs;
  for (size_t i = 0; i < g_read.listed_count; ++i) {
    std::string_view name = ListedAt(i);
    xattrs.emplace_back(name, name);
  }
  co_return xattrs;
}
// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the name.
RawBoolOr
Record(Context &, FillSnapshot snapshot, InodeId id, std::span<const std::pair<std::string, std::string>> xattrs) __asm__(
    "_ZN4dcfs10FillXattrsERNS_7ContextENS_12FillSnapshotElNSt3__14spanIKNS3_"
    "4pairINS3_12basic_stringIcNS3_11char_traitsIcEENS3_9allocatorIcEEEESB_"
    "EELm18446744073709551615EEE");
RawBoolOr Record(Context &, FillSnapshot snapshot, InodeId id,
                 std::span<const std::pair<std::string, std::string>> xattrs) {
  CheckMayAskTheCache(id);
  Check(g_read.read && !g_read.unread, "recorded-unread");
  Check(snapshot.seq == kReadSnapshot, "recorded-without-the-snapshot");
  Check(xattrs.size() == g_read.listed_count, "recorded-as-read");
  for (size_t i = 0; i < xattrs.size(); ++i) {
    Check(xattrs[i].first == ListedAt(i) && xattrs[i].second == ListedAt(i),
          "recorded-as-read");
  }
  g_read.recorded = true;
  bool fails = Fails(ReadStep::kRecordList);
  return {Inlined(fails ? kCannot : absl::StatusCode::kOk), !g_read.raced};
}
// NOLINTEND(misc-use-internal-linkage)

co::Co<absl::StatusOr<XattrBytes>> ListXattrsSized(Context &, Request &,
                                                   const Credentials &caller,
                                                   InodeId id, size_t size) {
  Check(id == kRequestInode && !g_request.removed, "read-of-another");
  co_return ListOnce(caller, size);
}
co::Co<absl::StatusOr<XattrBytes>> ListXattrsFdSized(Context &, Request &,
                                                     const Credentials &caller,
                                                     const FileDescriptor &fd,
                                                     size_t size) {
  CheckRemoved(fd);
  co_return ListOnce(caller, size);
}

namespace {

absl::Status TheServer(const Credentials &caller, int mode) {
  CheckTheCaller(caller);
  Check(g_read.may_ask, "asked-for-nothing");
  Check(mode == R_OK, "asked-for-another-right");
  if (Fails(ReadStep::kServer)) return Told(TheError());
  g_read.let_in = true;
  return absl::OkStatus();
}

}  // namespace

absl::Status AccessFdAs(const Credentials &caller, const FileDescriptor &fd,
                        int mode) {
  CheckRemoved(fd);
  return TheServer(caller, mode);
}
absl::Status AccessAs(Context &, Request &, const Credentials &caller,
                      InodeId id, int mode, FdRef open_fd) {
  CheckMayRead(id, open_fd);
  return TheServer(caller, mode);
}

// NOLINTBEGIN(readability-convert-member-functions-to-static): members of a
// class of dcfs's own.
absl::Status FuseRequest::ReplyBuf(std::string_view buf) {
  ++g_request.replies;
  g_read.said = Said::kBytes;
  g_read.length = buf.size();
  g_read.right_bytes = buf == g_read.right;
  if (g_request.failing == Step::kReply) return TheError();
  return absl::OkStatus();
}
absl::Status FuseRequest::ReplyXattrSize(size_t size) {
  ++g_request.replies;
  g_read.said = Said::kLength;
  g_read.length = size;
  if (g_request.failing == Step::kReply) return TheError();
  return absl::OkStatus();
}
// NOLINTEND(readability-convert-member-functions-to-static)

}  // namespace dcfs
