// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_NFS_MOUNT_STATS_H_
#define DCFS_NFS_MOUNT_STATS_H_
// What the kernel's NFS client tells of a mount in /proc/PID/mountstats.

#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs {

// What follows `name` ("events:") in the block of the one NFS mount in
// `mountstats`, the text of a /proc/PID/mountstats, without the space around
// it. An error if there is no such mount, or line of it, or if its numbers are
// not in the order of Linux v6.12, v6.18 and v7.3.
// Pinned: NfsFactsTest.TheSillyRenameCountSaysWhetherARemovalMadeANfsName
absl::StatusOr<std::string_view> NfsMountStat(std::string_view mountstats,
                                              std::string_view name);

}  // namespace dcfs

#endif  // DCFS_NFS_MOUNT_STATS_H_
