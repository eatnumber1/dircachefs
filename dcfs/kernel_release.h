// SPDX-License-Identifier: MIT
// What dcfs decides by the running kernel's release, uname(2)'s (as
// "6.12.114-0-virt"), where the kernel's behavior cannot be probed: a probe
// would have to stop the user's filesystem.
#ifndef DCFS_KERNEL_RELEASE_H_
#define DCFS_KERNEL_RELEASE_H_

#include <string_view>

namespace dcfs {

// Whether a kernel of release `release` fails syncfs(2) of a stopped ext4
// (FS_IOC_SHUTDOWN, or an error under errors=remount-ro): from Linux 6.13 on,
// by 150c174a6053 ("ext4: return error on syncfs after shutdown",
// v6.13-rc1), where 6.12's ext4_sync_fs returns 0 (fs/ext4/super.c:6303-6304
// at v6.12). No 6.12.y release carries it, to 6.12.114 (2026-10-21; where
// that was looked for: docs/design.md, "A crashed backing filesystem"), and
// kernel_facts_test (StoppedExt4FactsTest) fails if one does. What does not
// start with a major and a minor number is not known to have the change.
bool SyncfsReportsStoppedExt4(std::string_view release);

}  // namespace dcfs

#endif  // DCFS_KERNEL_RELEASE_H_
