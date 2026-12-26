// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/directories.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/fixed_array.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/dirents.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"

namespace dcfs {

absl::StatusOr<std::vector<std::string>> ListNames(const std::string &path) {
  absl::StatusOr<FileDescriptor> dir =
      BackingOpenat(DirFd::kCwd, path, O_RDONLY | O_DIRECTORY);
  if (absl::IsNotFound(dir.status())) return std::vector<std::string>();
  RETURN_IF_ERROR(dir.status());
  std::vector<std::string> names;
  // chosen: 32 KiB, room for many entries per getdents64 call; the loop reads
  // to the end, so any size lists the same names.
  constexpr size_t kBufferBytes = 32768;
  absl::FixedArray<char> buffer(kBufferBytes);
  ssize_t count = 0;
  do {
    ASSIGN_OR_RETURN(count,
                     BackingGetdents64(*dir, buffer.data(), buffer.size()));
    RETURN_IF_ERROR(ForEachDirentName(
        std::span<const char>(buffer).first(static_cast<size_t>(count)),
        [&](std::string_view name) { names.emplace_back(name); }));
  } while (count != 0);
  return names;
}

absl::Status MakeDirectoryPath(std::string_view path) {
  std::string prefix = path.starts_with('/') ? "/" : "";
  for (std::string_view part : absl::StrSplit(path, '/', absl::SkipEmpty())) {
    absl::StrAppend(&prefix, part);
    // The mode mkdir -p gives the directories it makes, before the umask.
    constexpr mode_t kDirectoryMode = 0777;
    if (absl::Status made = syscalls::mkdir(prefix, kDirectoryMode);
        !made.ok() && !absl::IsAlreadyExists(made)) {
      return made;
    }
    absl::StrAppend(&prefix, "/");
  }
  ASSIGN_OR_RETURN(struct stat found, syscalls::stat(path));
  if (!S_ISDIR(found.st_mode)) {
    return FailedPreconditionErrorBuilder() << path << " is not a directory";
  }
  return absl::OkStatus();
}

}  // namespace dcfs
