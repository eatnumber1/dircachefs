// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What dcfs decides by the running kernel's release, uname(2)'s (as
// "6.12.114-0-virt"), where the kernel's behavior cannot be probed: a probe
// would have to stop the user's filesystem.
#ifndef DCFS_KERNEL_RELEASE_H_
#define DCFS_KERNEL_RELEASE_H_

#include <cstdint>
#include <string_view>

namespace dcfs {

// Whether a kernel of release `release` fails syncfs(2) of a stopped ext4
// (FS_IOC_SHUTDOWN, or an error under errors=remount-ro): from Linux 6.13 on,
// by 150c174a6053 ("ext4: return error on syncfs after shutdown",
// v6.13-rc1), where 6.12's ext4_sync_fs returns 0 (fs/ext4/super.c:6303-6304
// at v6.12). No 6.12.y release carries it, to 6.12.114 (2026-10-21; where
// that was looked for: docs/design.md, "A crashed backing filesystem"), and
// kernel_facts_test (StoppedExt4FactsTest) would fail on a 6.12.y that does
// (it needs the 6.12 tier). What does not start with a major and a minor
// number is not known to have the change.
bool SyncfsReportsStoppedExt4(std::string_view release);

// Whether a kernel of release `release` fails syncfs(2) of a shut-down xfs:
// from Linux 5.17 on, where xfs_fs_sync_fs returns xfs_log_force's error
// (2d86293c7075, "xfs: return errors in xfs_fs_sync_fs") and sync_filesystem
// passes it on (5679897eb104, "vfs: make sync_filesystem return errors from
// ->sync_fs"), both v5.17-rc3. The floor's 6.12 is above it. Read from the
// source at v6.12 (fs/xfs/xfs_super.c:783-785, fs/xfs/xfs_log.c:2920-2921) and
// pinned on the guest's kernel by
// test/qemu/guest/kernel_facts_test.cc:ShutDownXfsFactsTest, not yet on a
// 6.12 tier (F613). What does not start with a major and a minor
// number is not known to have it.
bool SyncfsReportsStoppedXfs(std::string_view release);

// Whether a sync point may skip its fsync of the source's root: only for a
// filesystem known to fail syncfs(2) once it is stopped, which today is ext4
// (`f_type`, statfs(2)'s, EXT4_SUPER_MAGIC) on a kernel of that release and
// xfs (XFS_SUPER_MAGIC) on one of its. The others keep the fsync on every
// kernel: a stopped f2fs answers syncfs with 0 (f2fs_sync_fs,
// fs/f2fs/super.c:2139-2140, Linux v7.3-rc7) and fails every fsync
// (f2fs_sync_file, fs/f2fs/file.c:474-475, same version), and dcfs accepts f2fs
// sources.
bool SyncfsFailsOnStoppedSource(std::string_view release, int64_t f_type);

}  // namespace dcfs

#endif  // DCFS_KERNEL_RELEASE_H_
