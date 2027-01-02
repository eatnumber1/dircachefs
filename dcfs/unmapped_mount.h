// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A second mount of an idmapped SOURCE's filesystem, with no id mapping, for
// what the filesystem refuses to answer through an idmapped one
// (docs/plan/phases/14-identity-from-backing-fs.md, section 7).
#ifndef DCFS_UNMAPPED_MOUNT_H_
#define DCFS_UNMAPPED_MOUNT_H_

#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "fusewire/proc_dir.h"

namespace dcfs {

// What a mount that OpenUnmapped makes is for.
enum class MountFor { kReading, kWriting };

// The root directory of the filesystem that `source` is on, opened (without
// O_PATH) through a detached mount of its device, which is read-only unless it
// is for writing. The device is the
// one that this process's mount table names for a mount of the filesystem:
// FailedPrecondition if there is none any more. The kernel takes the superblock
// that exists, and makes none (fs/super.c:get_tree_bdev_flags, Linux v6.18).
// The mount goes with the descriptor.
// Pinned: XfsBulkstatTest.AnotherMountOfTheDeviceAnswersBesideAnIdmappedOne
absl::StatusOr<FileDescriptor> OpenUnmapped(const ProcDir &proc,
                                            const FileDescriptor &source,
                                            MountFor mount_for);

}  // namespace dcfs

#endif  // DCFS_UNMAPPED_MOUNT_H_
