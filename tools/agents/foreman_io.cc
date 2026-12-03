// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents/foreman_io.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cstddef>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"

namespace dcfs::foreman {

absl::Status WriteAll(const FileDescriptor &fd, std::string_view data) {
  while (!data.empty()) {
    ASSIGN_OR_RETURN(size_t written,
                     backing::Write(fd, data.data(), data.size()));
    if (written == 0) {
      return InternalErrorBuilder() << "a write made no progress";
    }
    data.remove_prefix(written);
  }
  return absl::OkStatus();
}

absl::Status FsyncDirectory(std::string_view dir) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(dir, O_RDONLY | O_DIRECTORY));
  return backing::Fsync(fd);
}

absl::Status MkdirDurable(std::string_view path, mode_t mode) {
  absl::Status made = syscalls::mkdir(path, mode);
  if (!made.ok() && !absl::IsAlreadyExists(made)) return made;
  size_t slash = path.rfind('/');
  std::string_view parent = ".";
  if (slash == 0) {
    parent = "/";
  } else if (slash != std::string_view::npos) {
    parent = path.substr(0, slash);
  }
  RETURN_IF_ERROR(FsyncDirectory(parent));
  return made;
}

}  // namespace dcfs::foreman
