// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents/foreman_children.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "google/protobuf/json/json.h"
#include "tools/agents/foreman.pb.h"
#include "tools/agents/foreman_io.h"

namespace dcfs::foreman {
namespace {

// The table's file mode: rw-r--r--, as the run's other files (chosen: the
// usual mode under umask 022).
constexpr mode_t kTableMode = 0644;

// proc_pid_stat(5) numbers the fields from 1; after the command name (field
// 2, in parentheses) the fields from 3 on are separated by spaces.
constexpr int kFirstFieldAfterComm = 3;
constexpr int kStartTimeField = 22;

}  // namespace

absl::StatusOr<std::string> ProcessStartTicks(pid_t pid) {
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      syscalls::open(absl::StrCat("/proc/", pid, "/stat"), O_RDONLY));
  ASSIGN_OR_RETURN(std::string stat, ReadAll(fd));
  // The command name may hold spaces and parentheses, so the fields after it
  // start after the last ')' (proc_pid_stat(5) says the same of comm).
  size_t close = stat.rfind(')');
  if (close == std::string::npos) {
    return InternalErrorBuilder() << "no command name in " << stat;
  }
  std::vector<std::string_view> fields = absl::StrSplit(
      std::string_view(stat).substr(close + 1), ' ', absl::SkipEmpty());
  size_t index = kStartTimeField - kFirstFieldAfterComm;
  if (index >= fields.size()) {
    return InternalErrorBuilder() << "too few fields in " << stat;
  }
  return std::string(fields[index]);
}

absl::Status WriteChildTable(std::string_view path, const ChildTable &table) {
  std::string json;
  RETURN_IF_ERROR(google::protobuf::json::MessageToJsonString(table, &json));
  std::string temporary = absl::StrCat(path, ".tmp");
  {
    ASSIGN_OR_RETURN(
        FileDescriptor fd,
        syscalls::open(temporary, O_WRONLY | O_CREAT | O_TRUNC, kTableMode));
    RETURN_IF_ERROR(WriteAll(fd, json));
    RETURN_IF_ERROR(backing::Fsync(fd));
  }
  return syscalls::rename(temporary, path);
}

}  // namespace dcfs::foreman
