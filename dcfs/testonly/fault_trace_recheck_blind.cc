// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A fault for the guests' trace validation of files (formal/reval.tla,
// test/qemu/BUILD.bazel's TRACE_DAEMON_FAULTS): every FS_IOC_GETFLAGS of a
// backing descriptor answers without FS_IMMUTABLE_FL, so DirCacheFS::Open's
// re-check of a writable open on a shared read-write descriptor lets an
// open of an immutable file through, as reval.tla's BugNoRecheck does.
// Linked, with -Wl,--wrap of IoctlFd (its mangled name, see
// dcfs/BUILD.bazel), only into //dcfs:main_static_traced_fault_recheck_blind,
// whose file trace reval.tla must reject at that open.

#include <linux/fs.h>

#include <cstddef>
#include <cstring>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "dcfs/fd.h"

namespace dcfs {

absl::StatusOr<std::string>
RealIoctlFd(const FileDescriptor &fd, unsigned int cmd, std::string_view in, size_t out_size) asm(
    "__real__ZN4dcfs7IoctlFdERKNS_14FileDescriptorEjNSt3__117basic_string_"
    "viewIcNS3_11char_traitsIcEEEEm");

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves this name, so it
// must be external
absl::StatusOr<std::string>
WrapIoctlFd(const FileDescriptor &fd, unsigned int cmd, std::string_view in, size_t out_size) asm(
    "__wrap__ZN4dcfs7IoctlFdERKNS_14FileDescriptorEjNSt3__117basic_string_"
    "viewIcNS3_11char_traitsIcEEEEm");
// NOLINTEND(misc-use-internal-linkage)

absl::StatusOr<std::string> WrapIoctlFd(const FileDescriptor &fd,
                                        unsigned int cmd, std::string_view in,
                                        size_t out_size) {
  absl::StatusOr<std::string> out = RealIoctlFd(fd, cmd, in, out_size);
  if (cmd != FS_IOC_GETFLAGS || !out.ok() || out->size() < sizeof(int)) {
    return out;
  }
  int flags = 0;
  std::memcpy(&flags, out->data(), sizeof(flags));
  flags &= ~FS_IMMUTABLE_FL;
  std::memcpy(out->data(), &flags, sizeof(flags));
  return out;
}

}  // namespace dcfs
