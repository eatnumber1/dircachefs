// Known-good source of door_defined_in_tu.query, read as
// dcfs/backing_syscalls.cc: each door of its header defined here, inside
// the namespace, qualified from an enclosing namespace, or qualified at file
// scope.
#include "tools/style_matchers/door_defined_in_tu_good.h"

#include "absl/status/status.h"

namespace dcfs::door_tu_good {

absl::Status InTheNamespace(int fd) {
  return fd < 0 ? absl::InvalidArgumentError("fd") : absl::OkStatus();
}

}  // namespace dcfs::door_tu_good

namespace dcfs {

absl::Status door_tu_good::QualifiedFromDcfs(int fd) {
  return fd < 0 ? absl::InvalidArgumentError("fd") : absl::OkStatus();
}

}  // namespace dcfs

absl::Status dcfs::door_tu_good::QualifiedAtFileScope(int fd) {
  return fd < 0 ? absl::InvalidArgumentError("fd") : absl::OkStatus();
}
