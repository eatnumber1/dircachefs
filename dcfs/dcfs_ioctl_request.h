// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// dcfs's own ioctl (dcfs_ioctl.h) as a typed request of syscalls::ioctl, as
// ioctl_requests.h has the kernel's. Apart from those, so that the system-call
// layer does not know dcfs.
#ifndef DCFS_DCFS_IOCTL_REQUEST_H_
#define DCFS_DCFS_IOCTL_REQUEST_H_

#include <string_view>

#include "bedrock/syscalls.h"
#include "dcfs/dcfs_ioctl.h"

// A sync point of the dcfs mount the file is on.
template <>
struct bedrock::IoctlRequest<dcfs::kDcfsIocSync> {
  static constexpr std::string_view kName = "DCFS_IOC_SYNC";
  using Argument = void;
};

#endif  // DCFS_DCFS_IOCTL_REQUEST_H_
