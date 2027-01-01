// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proof of its changes of an xattr
// (harness_xattr_change.cc), beside xattr_stubs.cc: the ways to the object, and
// the calls that change it. Each stub checks what it is asked for against the
// request, fails or not as the ghost says, and changes the ghost's object as
// setxattr(2) and removexattr(2) do.
#include <fcntl.h>
#include <linux/stat.h>
#include <sys/stat.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "ringwork/co.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"
#include "tools/parser_proof/xattr_change_ghost.h"
#include "tools/parser_proof/xattr_ghost.h"

namespace dcfs {

XattrChange g_xattr_change;

namespace {

absl::Status TheError() { return ErrnoToStatus(g_xattr.error, ""); }

// "/A", as xattr_stubs.cc's ProcFdPath makes of kPathFd.
bool IsThePath(std::string_view path) {
  return path.size() == 2 && path[1] == 'A' + int{kPathFd};
}

// Before a call that reaches the object or looks at it: those are the daemon's
// own (as_caller.h).
void CheckTheDaemons() {
  Check(!g_xattr.as_caller, "reached-as-the-caller");
  Check(!g_xattr_change.closed[kPathFd], "closed-descriptor");
}

// Each of the four calls that change an xattr.
absl::Status Change(XattrFd fd, bool remove, std::string_view name) {
  XattrChange &change = g_xattr_change;
  Check(g_xattr.as_caller, "changed-as-the-daemon");
  Check(!change.closed[fd], "closed-descriptor");
  Check(change.remove == remove && name == change.name.view(),
        "another-change");
  if (XattrCallFails()) {
    g_xattr.failed = FailedCall::kChange;
    return TheError();
  }
  ++change.changes;
  change.changed_by = fd;
  g_xattr.xattrs[0] = change.after;
  return absl::OkStatus();
}

absl::Status Set(XattrFd fd, std::string_view name,
                 std::span<const uint8_t> value, int flags) {
  const ShortBytes &wanted = g_xattr_change.value;
  Check(flags == g_xattr_change.flags, "flags");
  bool same = value.size() == wanted.length;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < wanted.length && i < value.size(); ++i) {
    same &= value[i] == static_cast<uint8_t>(wanted.bytes[i]);
  }
  Check(same, "value-that-is-set");
  return Change(fd, /*remove=*/false, name);
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

// A FileDescriptor and absl::StatusOr of one as they lie in memory. (No
// copy and no move: the caller gives the place, as for the real ones.)
struct RawFd {
  explicit RawFd(int number) : fd(number) {}
  RawFd(const RawFd &) = delete;
  RawFd &operator=(const RawFd &) = delete;
  RawFd(RawFd &&) = delete;
  RawFd &operator=(RawFd &&) = delete;
  ~RawFd() = default;
  int fd;
};
struct RawFdOr {
  RawFdOr(uintptr_t code, int number) : status(code), fd(number) {}
  RawFdOr(const RawFdOr &) = delete;
  RawFdOr &operator=(const RawFdOr &) = delete;
  RawFdOr(RawFdOr &&) = delete;
  RawFdOr &operator=(RawFdOr &&) = delete;
  ~RawFdOr() = default;
  uintptr_t status;
  int fd;
};

RawFd MakeNumberedFd(XattrFd fd) __asm__("_ZN4dcfs10NumberedFdEm");
RawFd MakeNumberedFd(XattrFd fd) { return RawFd(static_cast<int>(fd)); }

absl::Status CloseNumbered(int *absl_nonnull fd) __asm__(
    "_ZN7bedrock8syscalls5closeEONS_14FileDescriptorE");
absl::Status CloseNumbered(int *absl_nonnull fd) {
  bool &closed = g_xattr_change.closed[static_cast<size_t>(*fd)];
  Check(!closed, "closed-twice");
  closed = true;
  *fd = -1;
  return absl::OkStatus();
}

RawFdOr OpenTheNode(Context &, Request &, InodeId id, int flags) __asm__(
    "_ZN4dcfs8OpenNodeERNS_7ContextERNS_7RequestEli");
RawFdOr OpenTheNode(Context &, Request &, InodeId id, int flags) {
  Check(id == kXattrInode, "inode");
  Check(flags == (O_PATH | O_NOFOLLOW), "node-flags");
  Check(!g_xattr.as_caller, "reached-as-the-caller");
  if (XattrCallFails()) return {Inlined(TheError()), -1};
  // (Again, once the first is closed: the harnesses' "left-open".)
  Check(!g_xattr_change.opened[kPathFd] || g_xattr_change.closed[kPathFd],
        "opened-twice");
  g_xattr_change.opened[kPathFd] = true;
  g_xattr_change.closed[kPathFd] = false;
  return {Inlined(0), static_cast<int>(kPathFd)};
}

// (A FileDescriptor is its number alone.)
co::Co<absl::StatusOr<FileDescriptor>> WaitForTheNode(
    Context &ctx, Request &,
    InodeId id) __asm__("_ZN4dcfs10CoOpenNodeERNS_7ContextERNS_7RequestEl");
co::Co<absl::StatusOr<FileDescriptor>> WaitForTheNode(Context &ctx,
                                                      Request &request,
                                                      InodeId id) {
  AssertMayWaitForDisk();
  co_return OpenNode(ctx, request, id, O_PATH | O_NOFOLLOW);
}

RawFdOr
OpenThePath(DirFd dir, std::string_view path, int flags, mode_t mode) __asm__(
    "_ZN7bedrock13BackingOpenatENS_5DirFdENSt3__117basic_string_viewIcN"
    "S1_11char_traitsIcEEEEij");
RawFdOr OpenThePath(DirFd dir, std::string_view path, int flags, mode_t) {
  Check(dir.descriptor() == nullptr && IsThePath(path), "reopened-another");
  Check(flags == (O_RDONLY | O_CLOEXEC), "reopen-flags");
  // Another may block, or do something (dcfs/backing.cc).
  Check(S_ISREG(g_xattr_change.type) || S_ISDIR(g_xattr_change.type),
        "reopened-a-special-file");
  CheckTheDaemons();
  if (XattrCallFails()) return {Inlined(TheError()), -1};
  g_xattr_change.opened[kReopenedFd] = true;
  return {Inlined(0), static_cast<int>(kReopenedFd)};
}

struct RawStatx {
  uintptr_t status;
  struct statx value;
};
RawStatx TypeOfTheObject(DirFd, std::string_view, int, unsigned int) __asm__(
    "_ZN7bedrock12BackingStatxENS_5DirFdENSt3__117basic_string_viewIcNS1_11ch"
    "ar_traitsIcEEEEij");
RawStatx TypeOfTheObject(DirFd dir, std::string_view path, int flags,
                         unsigned int mask) {
  const FileDescriptor *fd = dir.descriptor();
  Check(fd != nullptr && ProcFdPath(*fd)[1] == 'A' + int{kPathFd} &&
            path.empty() && flags == AT_EMPTY_PATH && (mask & STATX_MODE) != 0,
        "statx");
  CheckTheDaemons();
  RawStatx raw = {.status = Inlined(0), .value = {}};
  raw.value.stx_mode = static_cast<uint16_t>(
      g_xattr_change.type | (Any32("permissions") & ~unsigned{S_IFMT}));
  if (XattrCallFails()) raw.status = Inlined(TheError());
  return raw;
}

// NOLINTEND(misc-use-internal-linkage)

namespace {

XattrFd NumberOf(const FileDescriptor &fd) {
  return static_cast<XattrFd>(ProcFdPath(fd)[1] - 'A');
}

}  // namespace

}  // namespace dcfs

namespace bedrock {

absl::Status BackingFsetxattr(const FileDescriptor &fd, std::string_view name,
                              std::span<const uint8_t> value, int flags) {
  dcfs::Check(dcfs::NumberOf(fd) != dcfs::kPathFd, "call-of-an-o-path");
  return dcfs::Set(dcfs::NumberOf(fd), name, value, flags);
}

absl::Status BackingFremovexattr(const FileDescriptor &fd,
                                 std::string_view name) {
  dcfs::Check(dcfs::NumberOf(fd) != dcfs::kPathFd, "call-of-an-o-path");
  return dcfs::Change(dcfs::NumberOf(fd), /*remove=*/true, name);
}

absl::Status BackingSetxattr(std::string_view path, std::string_view name,
                             std::span<const uint8_t> value, int flags) {
  dcfs::Check(dcfs::IsThePath(path), "changed-another");
  return dcfs::Set(dcfs::kPathFd, name, value, flags);
}

absl::Status BackingRemovexattr(std::string_view path, std::string_view name) {
  dcfs::Check(dcfs::IsThePath(path), "changed-another");
  return dcfs::Change(dcfs::kPathFd, /*remove=*/true, name);
}

}  // namespace bedrock
