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

#include <array>
#include <cstddef>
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

// What DCFS_IOC_STATS answers, all since dcfs started. Counts and seconds.
struct Stats {
  // What the source's disks did if they spin down after `spindown_seconds`.
  struct Spindown {
    int64_t spindown_seconds = 0;
    int64_t spinups_without_dcfs = 0;
    int64_t spinups_with_dcfs = 0;
    int64_t seconds_asleep_without_dcfs = 0;
    int64_t seconds_asleep_with_dcfs = 0;
    int64_t left_out = 0;
  };
  static constexpr size_t kSpindowns = 5;

  int64_t started_unix_seconds = 0;
  int64_t answered_unix_seconds = 0;
  int64_t metadata_requests = 0;
  int64_t metadata_requests_from_cache = 0;
  // 0 where dcfs cannot see the disks: `spindowns` then says nothing.
  int64_t sees_disks = 0;
  std::array<Spindown, kSpindowns> spindowns = {};
};

// DCFS_IOC_STATS, _IOR(0xDC, 2, a struct of 280 bytes), on any file or
// directory of a dcfs mount that is open, by any caller: writes a Stats to
// the argument. It asks nothing of the source's disks. Its size is in its
// number, so a dcfs whose Stats is another refuses it (ENOTTY).
inline constexpr uint32_t kDcfsIocStats = _IOR(kDcfsIoctlType, 2, struct Stats);
inline constexpr size_t kStatsBytes = 280;
static_assert(sizeof(Stats) == kStatsBytes);

}  // namespace dcfs

#endif  // DCFS_DCFS_IOCTL_H_
