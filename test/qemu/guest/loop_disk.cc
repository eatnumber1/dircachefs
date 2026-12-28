// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/loop_disk.h"

#include <fcntl.h>
#include <linux/fs.h>  // IWYU pragma: keep
#include <linux/loop.h>
#include <sys/mount.h>
#include <sys/types.h>

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/testonly/ioctl_named_requests.h"

namespace dcfs {

absl::StatusOr<std::string> LoopOver(const std::string &file, off_t bytes) {
  ASSIGN_OR_RETURN(FileDescriptor image,
                   BackingOpenat(DirFd::kCwd, file, O_CREAT | O_RDWR, 0600));
  RETURN_IF_ERROR(BackingFtruncate(image, bytes));
  ASSIGN_OR_RETURN(FileDescriptor control,
                   BackingOpenat(DirFd::kCwd, "/dev/loop-control", O_RDWR));
  ASSIGN_OR_RETURN(int number, BackingIoctl<LOOP_CTL_GET_FREE>(control));
  std::string path = absl::StrCat("/dev/loop", number);
  ASSIGN_OR_RETURN(FileDescriptor loop,
                   BackingOpenat(DirFd::kCwd, path, O_RDWR));
  loop_config config = {};
  RETURN_IF_ERROR(ConfigureLoopDevice(loop, config, image));
  return path;
}

absl::StatusOr<uint64_t> BytesOf(std::string_view device) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, device, O_RDONLY));
  uint64_t bytes = 0;
  RETURN_IF_ERROR(BackingIoctl<BLKGETSIZE64>(fd, &bytes).status());
  return bytes;
}

}  // namespace dcfs
