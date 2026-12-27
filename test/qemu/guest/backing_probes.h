// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_BACKING_PROBES_H_
#define TEST_QEMU_GUEST_BACKING_PROBES_H_

// What the guest tests that compare dcfs with its backing share: a syscall's
// result as text, the page cache residency of a backing file, and the stacked
// overlayfs that makes the kernel refuse FUSE passthrough, with the log line
// that says it did.

#include <cstddef>
#include <string>
#include <string_view>
#include <type_traits>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "test/qemu/guest/aligned_buffer.h"  // IWYU pragma: export

namespace dcfs {

// `dir` and `name` joined by a slash.
std::string Path(std::string_view dir, std::string_view name);

// "yes" or "no".
std::string_view YesNo(bool b);

// A syscall's result as text: the value (yes or no for a bool), or "-1 " and
// the errno's name, as "-1 EINVAL".
template <typename T>
std::string Outcome(const absl::StatusOr<T> &result) {
  if (!result.ok()) {
    return absl::StrCat("-1 ",
                        ErrnoToErrorName(StatusToErrno(result.status())));
  }
  if constexpr (std::is_same_v<T, bool>) {
    return std::string(YesNo(*result));
  } else {
    return absl::StrCat(*result);
  }
}

// A call that returns nothing, as `Outcome` of its result would show a 0.
inline std::string Outcome(const absl::Status &result) {
  if (!result.ok()) {
    return absl::StrCat("-1 ", ErrnoToErrorName(StatusToErrno(result)));
  }
  return "0";
}

// The number of pages of `path`'s first `length` bytes that are in its page
// cache. mincore(2) on a file mapping reports page cache residency and a
// mapping makes no page resident until it is touched, so nothing here changes
// the answer.
absl::StatusOr<size_t> ResidentPages(std::string_view path, size_t length);

// Mounts an overlayfs of `lower` (a directory) over a fresh upper layer under
// `root`, named `name`, and returns its merged directory. nfs_export=on lets
// dcfs open files by handle. An overlayfs over the test disk has stack depth
// 1, which dcfs declares, and gets passthrough; one over that has depth 2,
// and the kernel leaves passthrough off for a FUSE connection that declares
// it (fs/fuse/inode.c:process_init_reply, Linux v7.3-rc7).
absl::StatusOr<std::string> Overlay(std::string_view root,
                                    std::string_view name,
                                    std::string_view lower);

// What dcfs logs, once per connection, for the first backing file the kernel
// refused passthrough with ELOOP: its filesystem is at or above the depth the
// connection declared (fs/fuse/backing.c:fuse_backing_open, Linux v7.3-rc7).
inline constexpr std::string_view kTooDeep =
    "the kernel refused passthrough for a backing file stacked too deep";

// What dcfs logs, once per connection, when the kernel left passthrough off
// for it: its first backing open fails with EPERM
// (fs/fuse/backing.c:fuse_backing_open, Linux v7.3-rc7).
inline constexpr std::string_view kPassthroughOff =
    "the kernel left FUSE passthrough off for this connection";

// What libfuse logs for each passthrough registration that fails, which dcfs
// no longer asks libfuse for.
inline constexpr std::string_view kLibfuseRefusal = "passthrough_open:";

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_BACKING_PROBES_H_
