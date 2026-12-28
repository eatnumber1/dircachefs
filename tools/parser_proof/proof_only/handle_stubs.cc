// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The two calls of dcfs/file_handle.cc, for the proof of it: each checks what
// it is asked, and answers with the ghost's handle, a descriptor or any errno.
#include <fcntl.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "tools/parser_proof/handle_ghost.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {

HandleGhost g_kernel = {};

FileDescriptor Numbered(int number) {
  FileDescriptor fd;
  *reinterpret_cast<int *>(&fd) = number;
  return fd;
}

int NumberOf(const FileDescriptor &fd) {
  return *reinterpret_cast<const int *>(&fd);
}

namespace {

// Whether the call is refused.
bool Refuses() {
  ++g_kernel.calls;
  if (!Either("refused")) return false;
  constexpr uint32_t kMaxErrno = 4095;  // include/linux/err.h
  g_kernel.error = static_cast<int>(Any32UpTo("errno", kMaxErrno));
  Assume(g_kernel.error != 0);
  return true;
}

}  // namespace

// The linker resolves this name, as the symbol it overrides.
// NOLINTBEGIN(misc-use-internal-linkage)
absl::Status CloseHandles(int *absl_nonnull fd) __asm__(
    "_ZN7bedrock8syscalls5closeEONS_14FileDescriptorE");
absl::Status CloseHandles(int *absl_nonnull fd) {
  if (*fd == kFirstOpened) g_kernel.holds_first = false;
  *fd = -1;
  return absl::OkStatus();
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs

namespace bedrock {

using dcfs::Check;
using dcfs::g_kernel;

absl::Status BackingNameToHandleAt(DirFd dirfd, std::string_view pathname,
                                   file_handle &handle, int &mount_id,
                                   int flags) {
  Check(dcfs::NumberOf(*dirfd.descriptor()) == dcfs::kObject, "of-another");
  Check(pathname == g_kernel.name && flags == g_kernel.name_flags,
        "another-name");
  Check(handle.handle_bytes == MAX_HANDLE_SZ, "too-little-room");
  Check(g_kernel.calls == 0, "asked-again");
  if (dcfs::Refuses()) return ErrnoToStatus(g_kernel.error, "");
  mount_id = 0;
  handle.handle_type = g_kernel.type;
  handle.handle_bytes = static_cast<unsigned int>(g_kernel.length);
  std::span<uint8_t> bytes = SpanOf<uint8_t>(handle.f_handle, g_kernel.length);
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < g_kernel.length; ++i) bytes[i] = g_kernel.bytes[i];
  return absl::OkStatus();
}

absl::StatusOr<FileDescriptor> BackingOpenByHandleAt(
    const FileDescriptor &mount_fd, const file_handle &handle, int flags) {
  bool first =
      g_kernel.is_directory && !g_kernel.quietly && g_kernel.calls == 0;
  bool on_no_atime = g_kernel.quietly || first;
  Check(dcfs::NumberOf(mount_fd) ==
            (on_no_atime ? dcfs::kNoAtime : dcfs::kSource),
        "on-another-mount");
  Check(flags == (first ? O_PATH : g_kernel.flags), "other-flags");
  Check(g_kernel.calls == 0 || g_kernel.holds_first, "first-let-go");
  bool same = handle.handle_type == g_kernel.type &&
              handle.handle_bytes == g_kernel.length;
  Check(same, "another-handle");
  std::span<const uint8_t> bytes =
      SpanOf<const uint8_t>(handle.f_handle, g_kernel.length);
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < g_kernel.length; ++i) {
    same &= bytes[i] == g_kernel.bytes[i];
  }
  Check(same, "other-bytes");
  int number = dcfs::kFirstOpened + g_kernel.calls;
  if (dcfs::Refuses()) return ErrnoToStatus(g_kernel.error, "");
  if (first) g_kernel.holds_first = true;
  return dcfs::Numbered(first ? number : dcfs::kFirstOpened + 1);
}

}  // namespace bedrock
