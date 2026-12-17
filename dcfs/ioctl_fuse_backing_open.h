// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The one ioctl request that names a descriptor: apart from ioctl_requests.h
// so that the FUSE headers it needs stay out of what includes that.
#ifndef DCFS_IOCTL_FUSE_BACKING_OPEN_H_
#define DCFS_IOCTL_FUSE_BACKING_OPEN_H_

#include <linux/fuse.h>

#include <string_view>

#include "absl/status/statusor.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"

namespace dcfs {

// FUSE_DEV_IOC_BACKING_OPEN on the FUSE device: registers `backing` as a
// passthrough backing file and returns its backing id, or the kernel's errno
// (fs/fuse/backing.c:fuse_backing_open, Linux v7.3-rc7). The kernel takes a
// struct with the descriptor's number, which only syscalls.cc may read.
template <>
struct IoctlRequest<FUSE_DEV_IOC_BACKING_OPEN> {
  static constexpr std::string_view kName = "FUSE_DEV_IOC_BACKING_OPEN";
  using Argument = const FileDescriptor &;
  static struct fuse_backing_map Prepare(const FileDescriptor &backing);
};

}  // namespace dcfs

#endif  // DCFS_IOCTL_FUSE_BACKING_OPEN_H_
