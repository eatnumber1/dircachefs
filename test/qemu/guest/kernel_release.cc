// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/kernel_release.h"

#include <sys/utsname.h>

#include <string_view>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"

namespace dcfs {

absl::StatusOr<bool> KernelIsAtLeast(int major, int minor) {
  ASSIGN_OR_RETURN(struct utsname uts, syscalls::uname());
  std::vector<std::string_view> parts =
      absl::StrSplit(uts.release, absl::ByAnyChar(".-"));
  int running_major = 0;
  int running_minor = 0;
  if (parts.size() < 2 || !absl::SimpleAtoi(parts[0], &running_major) ||
      !absl::SimpleAtoi(parts[1], &running_minor)) {
    return InternalErrorBuilder() << "kernel release " << uts.release;
  }
  return running_major > major ||
         (running_major == major && running_minor >= minor);
}

}  // namespace dcfs
