// SPDX-License-Identifier: MIT
#include "tools/agents/foreman_io.h"

#include <cstddef>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"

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

}  // namespace dcfs::foreman
