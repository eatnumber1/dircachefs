// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_PROC_FILE_H_
#define DCFS_PROC_FILE_H_

#include <sys/types.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs {

// The whole text of the procfs file at `path` (/proc/self/mountinfo,
// /proc/<pid>/task/<tid>/status), read to its end. procfs makes each one
// as it is read; nothing on the backing filesystem is touched, and a
// poisoned backing door (dcfs/backing_door.h) does not stop it.
absl::StatusOr<std::string> ReadProcFile(std::string_view path);

// The mount table of this process's mount namespace (proc_pid_mountinfo(5)),
// whole.
absl::StatusOr<std::string> ReadMountinfo();

// The start time of the process `pid`, in clock ticks after boot: with its
// pid, what tells it from a later process that reuses the pid (proc(5),
// /proc/<pid>/stat, field 22). A zombie keeps it until it is reaped.
absl::StatusOr<uint64_t> ProcessStartTime(pid_t pid);

// The start time in the text of a /proc/<pid>/stat; nullopt if it has none.
std::optional<uint64_t> StartTimeOfStat(std::string_view stat);

}  // namespace dcfs

#endif  // DCFS_PROC_FILE_H_
