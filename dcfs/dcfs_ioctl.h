// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_DCFS_IOCTL_H_
#define DCFS_DCFS_IOCTL_H_

// The ioctls dcfs itself answers on a file of a dcfs mount, for programs to
// use. docs/manual.md, "Making a dcfs mount durable", says what each does and
// the errors it returns; a C program writes the number as its comment gives it.
//
// Every dcfs ioctl has the type byte 0xDC, which no driver or filesystem of
// Linux registers (Documentation/userspace-api/ioctl/ioctl-number.rst, Linux
// v7.3-rc7, lists none), so it is none of the backing filesystem's ioctls
// that dcfs forwards (DirCacheFS::Ioctl's allowlist: types 'f', 'X' and
// 0x94). dcfs matches the whole number, its direction and size included.
// Read, not pinned: a list in the documentation, which no kernel runs.

// _IO's home (include-cleaner names it; <sys/ioctl.h> reaches it through
// <linux/ioctl.h> and <asm/ioctl.h>, which on x86-64 and arm64 is this).
#include <asm-generic/ioctl.h>

#include <cstdint>

namespace dcfs {

inline constexpr uint32_t kDcfsIoctlType = 0xDC;

// DCFS_IOC_SYNC, _IO(0xDC, 1), on any file of a dcfs mount, by any caller:
// a sync point now. dcfs runs syncfs(2) on every backing filesystem it
// serves, clears its record of what changed since the last one, and makes
// its cache's commits durable, then answers 0. On failure it answers the
// first error, and nothing is known durable. What syncfs(2) of the backing
// would give, until syncfs(2) of the dcfs mount reaches dcfs (the kernel
// does not send it to a /dev/fuse server). No argument.
inline constexpr uint32_t kDcfsIocSync = _IO(kDcfsIoctlType, 1);

}  // namespace dcfs

#endif  // DCFS_DCFS_IOCTL_H_
