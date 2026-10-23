// SPDX-License-Identifier: MIT
#include "dcfs/syscalls_flock.h"

#include <sys/file.h>

#include <cerrno>

#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "dcfs/status.h"

namespace dcfs::syscalls {

absl::Status flock(int fd, int operation) {
  if (::flock(fd, operation) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("flock(", fd, ")"));
  }
  return absl::OkStatus();
}

}  // namespace dcfs::syscalls
