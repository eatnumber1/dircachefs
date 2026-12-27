// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A fault for the guests' trace validation of files (formal/reval.tla,
// test/qemu/BUILD.bazel's TRACE_DAEMON_FAULTS): a reopen for writing that the
// backing refuses with EPERM (an immutable file) answers with a descriptor
// that reads, so DirCacheFS::ReopenToWrite lets a writable open of an
// immutable file through, as reval.tla's BugNoRecheck does. Linked, with
// -Wl,--wrap of ReopenFd (its mangled name, see dcfs/BUILD.bazel), only into
// //dcfs:main_static_traced_fault_recheck_blind, whose file trace reval.tla
// must reject at that open.

#include <fcntl.h>

#include <cerrno>

#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"

namespace dcfs {

absl::StatusOr<FileDescriptor> RealReopenFd(
    const FileDescriptor &fd,
    int flags) asm("__real__ZN4dcfs8ReopenFdERKN7bedrock14FileDescriptorEi");

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves this name, so it
// must be external
absl::StatusOr<FileDescriptor> WrapReopenFd(
    const FileDescriptor &fd,
    int flags) asm("__wrap__ZN4dcfs8ReopenFdERKN7bedrock14FileDescriptorEi");
// NOLINTEND(misc-use-internal-linkage)

absl::StatusOr<FileDescriptor> WrapReopenFd(const FileDescriptor &fd,
                                            int flags) {
  absl::StatusOr<FileDescriptor> opened = RealReopenFd(fd, flags);
  if ((flags & O_ACCMODE) == O_RDONLY ||
      StatusToErrno(opened.status()) != EPERM) {
    return opened;
  }
  return RealReopenFd(fd, O_RDONLY | O_CLOEXEC);
}

}  // namespace dcfs
