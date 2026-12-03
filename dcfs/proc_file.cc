// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/proc_file.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"

namespace dcfs {

absl::StatusOr<std::string> ReadProcFile(std::string_view path) {
  // procfs is not the backing filesystem, so the open and the read are
  // syscalls.h's, which pass no backing door: a daemon whose door is poisoned
  // (dcfs/backing_door.h) still reads its mount table.
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_RDONLY));
  std::string contents;
  char buf[65536];
  while (true) {
    ASSIGN_OR_RETURN(size_t n, syscalls::read(fd, buf, sizeof(buf)));
    if (n == 0) return contents;
    contents.append(buf, n);
  }
}

absl::StatusOr<std::string> ReadMountinfo() {
  return ReadProcFile("/proc/self/mountinfo");
}

absl::StatusOr<uint64_t> ProcessStartTime(pid_t pid) {
  ASSIGN_OR_RETURN(std::string stat,
                   ReadProcFile(absl::StrCat("/proc/", pid, "/stat")));
  std::optional<uint64_t> start = StartTimeOfStat(stat);
  if (!start.has_value()) {
    return InternalErrorBuilder()
           << "/proc/" << pid << "/stat has no start time: " << stat;
  }
  return *start;
}

std::optional<uint64_t> StartTimeOfStat(std::string_view stat) {
  // The command, field 2, is in parentheses and may hold any byte: the fields
  // after it start after its last ')'. The start time is field 22, the 20th
  // after the command.
  size_t paren = stat.rfind(')');
  if (paren == std::string_view::npos) return std::nullopt;
  std::vector<std::string_view> after =
      absl::StrSplit(stat.substr(paren + 1), ' ', absl::SkipEmpty());
  uint64_t start = 0;
  if (after.size() < 20 || !absl::SimpleAtoi(after[19], &start)) {
    return std::nullopt;
  }
  return start;
}

}  // namespace dcfs
