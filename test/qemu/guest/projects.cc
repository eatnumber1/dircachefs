// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/projects.h"

#include <fcntl.h>
#include <linux/fs.h>

#include <cstdint>
#include <string>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep

namespace dcfs {

absl::Status SetProject(const std::string &directory, uint32_t project,
                        Inherited inherited) {
  ASSIGN_OR_RETURN(FileDescriptor fd, BackingOpenat(DirFd::kCwd, directory,
                                                    O_RDONLY | O_DIRECTORY));
  struct fsxattr attr = {};
  RETURN_IF_ERROR(BackingIoctl<FS_IOC_FSGETXATTR>(fd, &attr).status());
  attr.fsx_projid = project;
  if (inherited == Inherited::kYes) attr.fsx_xflags |= FS_XFLAG_PROJINHERIT;
  return BackingIoctl<FS_IOC_FSSETXATTR>(fd, &attr).status();
}

absl::StatusOr<uint32_t> ProjectOf(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY));
  struct fsxattr attr = {};
  RETURN_IF_ERROR(BackingIoctl<FS_IOC_FSGETXATTR>(fd, &attr).status());
  return attr.fsx_projid;
}

}  // namespace dcfs
