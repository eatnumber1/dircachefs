// Known-good header of door_defined_in_tu.query, read as
// dcfs/backing_syscalls.h: every door it declares is defined in
// door_defined_in_tu_good.cc, read as dcfs/backing_syscalls.cc, or here
// (a template), or deleted.
#ifndef TOOLS_STYLE_MATCHERS_DOOR_DEFINED_IN_TU_GOOD_H_
#define TOOLS_STYLE_MATCHERS_DOOR_DEFINED_IN_TU_GOOD_H_

#include "absl/status/status.h"

namespace dcfs::door_tu_good {

absl::Status InTheNamespace(int fd);
absl::Status QualifiedFromDcfs(int fd);
absl::Status QualifiedAtFileScope(int fd);

absl::Status InHeader(int fd, auto &&...args) {
  return fd < static_cast<int>(sizeof...(args))
             ? absl::InvalidArgumentError("fd")
             : absl::OkStatus();
}

absl::Status Gone(int fd) = delete;

}  // namespace dcfs::door_tu_good

#endif  // TOOLS_STYLE_MATCHERS_DOOR_DEFINED_IN_TU_GOOD_H_
