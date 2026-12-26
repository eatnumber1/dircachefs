// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_IOCTL_ALLOWING_O_PATH_H_
#define DCFS_IOCTL_ALLOWING_O_PATH_H_

#include <fcntl.h>

#include <cerrno>
#include <cstdint>
#include <string>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"

namespace dcfs {

// ioctl(2) unconditionally refuses O_PATH descriptors with EBADF, even for
// ioctls such as FS_IOC_GETFSUUID that only need `fd` to identify a
// filesystem and would otherwise be safe to allow. Route around this by
// reopening the same file through /proc/self/fd/<fd>, a standard technique
// for performing fd-level operations on an O_PATH descriptor. This adds an
// extra open()+close() only on the O_PATH path; a directly-usable fd is
// unaffected.
template <uint64_t kRequest>
  requires IoctlWithArgument<kRequest>
absl::Status IoctlAllowingOPath(const FileDescriptor &fd,
                                typename IoctlRequest<kRequest>::Argument arg) {
  absl::StatusOr<int> rc = BackingIoctl<kRequest>(fd, arg);
  if (rc.ok()) return absl::OkStatus();
  if (StatusToErrno(rc.status()) != EBADF) return rc.status();

  std::string proc_path = ProcFdPath(fd);
  ASSIGN_OR_RETURN(
      FileDescriptor reopened,
      BackingOpenat(DirFd::kCwd, proc_path, O_RDONLY | O_NONBLOCK | O_NOCTTY));
  return BackingIoctl<kRequest>(reopened, arg).status();
}

}  // namespace dcfs

#endif  // DCFS_IOCTL_ALLOWING_O_PATH_H_
