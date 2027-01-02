// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_XFS_GENERATION_H_
#define DCFS_XFS_GENERATION_H_

#include <cstdint>

#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace dcfs {

// The generation of xfs's inode `ino`, asked through `fd`, any regular file
// or directory of the filesystem, opened without O_PATH
// (XFS_IOC_FSBULKSTAT_SINGLE; CAP_SYS_ADMIN).
// ENOENT or EINVAL if no object has the number; EINVAL too if `fd` is on an
// idmapped mount, whatever the number.
// Pinned: XfsBulkstatTest.AFreedInodeIsAnErrorAndNotAnotherInode
// Pinned: XfsBulkstatTest.AnIdmappedMountRefusesIt
absl::StatusOr<uint32_t> XfsGeneration(const FileDescriptor &fd, uint64_t ino);

// The size that the disk has of the inode `ino`, asked in the same way, with
// the same errors. A stat shows another while data that grew the file is not
// written, and for ever where it could not be.
// Pinned: FailedDataTest.TheFilesystemKnowsWhatTheDiskHas
absl::StatusOr<uint64_t> XfsSizeOnDisk(const FileDescriptor &fd, uint64_t ino);

// The inode number of the root directory of `fd`'s filesystem, asked in the
// same way (XFS_IOC_BULKSTAT).
// Pinned: HandleIdentityTest.XfsSaysWhichInodeItsRootIs
absl::StatusOr<uint64_t> XfsRootInode(const FileDescriptor &fd);

}  // namespace dcfs

#endif  // DCFS_XFS_GENERATION_H_
