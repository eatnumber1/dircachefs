// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_MOUNTPOINTS_H_
#define DCFS_MOUNTPOINTS_H_

#include <linux/stat.h>

#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "absl/base/thread_annotations.h"
#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/disk_wait.h"
#include "dcfs/file_handle.h"

namespace dcfs {

// the `mountpoints=` names (HelperOptions::mountpoints), before the cache is
// read: each must be a directory of SOURCE's root on the backing, which a
// mount can cover; a usage mistake otherwise. `filesystem` is SOURCE's
// (ProbeRoot's).
absl::StatusOr<MountpointsOnBacking> CheckMountpointsOnBacking(
    const BackingFilesystem &filesystem, const FileDescriptor &source_fd,
    std::span<const std::string> names)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

}  // namespace dcfs

#endif  // DCFS_MOUNTPOINTS_H_
