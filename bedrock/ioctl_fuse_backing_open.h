// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The one ioctl request that names a descriptor: apart from ioctl_requests.h
// so that the FUSE headers it needs stay out of what includes that.
#ifndef BEDROCK_IOCTL_FUSE_BACKING_OPEN_H_
#define BEDROCK_IOCTL_FUSE_BACKING_OPEN_H_

#include <linux/fuse.h>

#include <cstdint>
#include <string_view>

#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"

namespace bedrock {

// FUSE_DEV_IOC_BACKING_OPEN on the FUSE device: registers `backing` as a
// passthrough backing file and returns its backing id, or the kernel's errno
// (fs/fuse/backing.c:fuse_backing_open, Linux v7.3-rc7). The kernel takes a
// struct with the descriptor's number, which only syscalls.cc may read.
// Pinned: BackingCallsFactsTest.FusePassthroughRegistersRegularFilesOnly
template <>
struct IoctlRequest<FUSE_DEV_IOC_BACKING_OPEN> {
  static constexpr std::string_view kName = "FUSE_DEV_IOC_BACKING_OPEN";
  using Argument = const FileDescriptor &;
  static struct fuse_backing_map Prepare(const FileDescriptor &backing);
};

// FUSE_DEV_IOC_BACKING_CLOSE on the FUSE device: undoes a registration, by
// the backing id FUSE_DEV_IOC_BACKING_OPEN returned
// (fs/fuse/backing.c:fuse_backing_close, Linux v7.3-rc7). What libfuse
// 3.18.2's fuse_passthrough_close sends (lib/fuse_lowlevel.c).
// Pinned: FusePassthroughFactsTest.AnOpenGoesOnAfterItsRegistrationEnds
template <>
struct IoctlRequest<FUSE_DEV_IOC_BACKING_CLOSE> {
  static constexpr std::string_view kName = "FUSE_DEV_IOC_BACKING_CLOSE";
  using Argument = const uint32_t *;
};

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_IOCTL_FUSE_BACKING_OPEN_H_
