// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The ioctl(2) requests whose argument names another descriptor by its
// number, which only bedrock/testonly/files.h may read (DescriptorNumber): the
// argument is the struct and the descriptor, and Prepare puts the number in.
#ifndef BEDROCK_TESTONLY_IOCTL_NAMED_REQUESTS_H_
#define BEDROCK_TESTONLY_IOCTL_NAMED_REQUESTS_H_

#include <linux/btrfs.h>
#include <linux/loop.h>

#include <string_view>

#include "absl/status/status.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"

namespace bedrock {

// `args`, whose `fd` field is to name `named`.
template <typename Args>
struct NamedDescriptorArgument {
  Args &args;
  const FileDescriptor &named;
};

// BTRFS_IOC_SNAP_CREATE_V2 on a parent directory names the subvolume to
// snapshot so (fs/btrfs/ioctl.c:btrfs_ioctl_snap_create_v2, Linux v6.18).
template <>
struct IoctlRequest<BTRFS_IOC_SNAP_CREATE_V2> {
  static constexpr std::string_view kName = "BTRFS_IOC_SNAP_CREATE_V2";
  using Argument = NamedDescriptorArgument<struct btrfs_ioctl_vol_args_v2>;
  static struct btrfs_ioctl_vol_args_v2 &Prepare(Argument argument) {
    NameDescriptor(argument.args, argument.named);
    return argument.args;
  }
};

// LOOP_CONFIGURE names the file that backs the loop device.
template <>
struct IoctlRequest<LOOP_CONFIGURE> {
  static constexpr std::string_view kName = "LOOP_CONFIGURE";
  using Argument = NamedDescriptorArgument<struct loop_config>;
  static struct loop_config &Prepare(Argument argument) {
    NameDescriptor(argument.args, argument.named);
    return argument.args;
  }
};

// LOOP_CONFIGURE on the loop device `loop`, backed by the file `backing`.
inline absl::Status ConfigureLoopDevice(const FileDescriptor &loop,
                                        struct loop_config &config,
                                        const FileDescriptor &backing) {
  return BackingIoctl<LOOP_CONFIGURE>(loop, {.args = config, .named = backing})
      .status();
}

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_TESTONLY_IOCTL_NAMED_REQUESTS_H_
