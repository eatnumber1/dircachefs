// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef BEDROCK_PROC_FILE_H_
#define BEDROCK_PROC_FILE_H_

#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace bedrock {

// The whole text of the procfs or sysfs file at `path`
// (/proc/self/mountinfo, /proc/<pid>/task/<tid>/status,
// /sys/dev/block/M:N/uevent), read to its end. procfs makes each one
// as it is read; nothing on the backing filesystem is touched.
absl::StatusOr<std::string> ReadProcFile(std::string_view path);
// That of one that is open, from its start, as it is now.
absl::StatusOr<std::string> ReadProcFile(const FileDescriptor &file);

// The mount table of this process's mount namespace (proc_pid_mountinfo(5)),
// whole.
absl::StatusOr<std::string> ReadMountinfo();

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_PROC_FILE_H_
