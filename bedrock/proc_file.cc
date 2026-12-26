// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/proc_file.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cstddef>
#include <string>
#include <string_view>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"

namespace dcfs {

absl::StatusOr<std::string> ReadProcFile(std::string_view path) {
  // procfs is not the backing filesystem, so the open and the read are
  // syscalls.h's.
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_RDONLY));
  return ReadProcFile(fd);
}

absl::StatusOr<std::string> ReadProcFile(const FileDescriptor &file) {
  std::string contents;
  char buf[65536];
  while (true) {
    ASSIGN_OR_RETURN(size_t n,
                     syscalls::pread(file, buf, sizeof(buf),
                                     static_cast<off_t>(contents.size())));
    if (n == 0) return contents;
    contents.append(buf, n);
  }
}

absl::StatusOr<std::string> ReadMountinfo() {
  return ReadProcFile("/proc/self/mountinfo");
}

}  // namespace dcfs
