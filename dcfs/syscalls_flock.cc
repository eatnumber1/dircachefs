// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/syscalls_flock.h"

#include <sys/file.h>

#include <cerrno>

#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "bedrock/fd.h"
#include "bedrock/fd_raw.h"
#include "bedrock/status.h"

namespace dcfs::syscalls {

absl::Status flock(const FileDescriptor &fd, int operation) {
  if (::flock(FdAccess::Get(fd), operation) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("flock(", FdAccess::Get(fd), ")"));
  }
  return absl::OkStatus();
}

}  // namespace dcfs::syscalls
