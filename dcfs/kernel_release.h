// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What dcfs decides by the running kernel's release, uname(2)'s (as
// "6.12.114-0-virt"), where the kernel's behavior cannot be probed: a probe
// would have to stop the user's filesystem.
#ifndef DCFS_KERNEL_RELEASE_H_
#define DCFS_KERNEL_RELEASE_H_

#include <cstdint>
#include <string_view>

namespace dcfs {

// Whether a sync point may skip its fsync of the source's root: only for a
// filesystem known to fail syncfs(2) once it is stopped, on a kernel of that
// release (BackingFilesystem::syncfs_fails_when_stopped, which holds which and
// from when). The others keep the fsync on every kernel: a stopped f2fs
// answers syncfs with 0 (f2fs_sync_fs, fs/f2fs/super.c:2139-2140, Linux
// v7.3-rc7) and fails every fsync (f2fs_sync_file, fs/f2fs/file.c:474-475,
// same version), and dcfs accepts f2fs sources.
//
// This wrapper goes when backing.cc reads the field from the
// BackingFilesystem it makes at the start (the second half of F3062).
bool SyncfsFailsOnStoppedSource(std::string_view release, int64_t f_type);

}  // namespace dcfs

#endif  // DCFS_KERNEL_RELEASE_H_
