// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/proc_file.h"

#include <fcntl.h>

#include <cstddef>
#include <string>
#include <string_view>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "dcfs/fd.h"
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

}  // namespace dcfs
