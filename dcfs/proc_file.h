// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_PROC_FILE_H_
#define DCFS_PROC_FILE_H_

#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs {

// The whole text of the procfs or sysfs file at `path`
// (/proc/self/mountinfo, /proc/<pid>/task/<tid>/status,
// /sys/dev/block/M:N/uevent), read to its end. procfs makes each one
// as it is read; nothing on the backing filesystem is touched, and a
// poisoned backing door (dcfs/backing_door.h) does not stop it.
absl::StatusOr<std::string> ReadProcFile(std::string_view path);

// The mount table of this process's mount namespace (proc_pid_mountinfo(5)),
// whole.
absl::StatusOr<std::string> ReadMountinfo();

}  // namespace dcfs

#endif  // DCFS_PROC_FILE_H_
