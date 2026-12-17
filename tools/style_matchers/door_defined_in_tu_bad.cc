// Known-bad source of door_defined_in_tu.query, read as
// dcfs/backing_syscalls.cc: it defines none of the doors its header marks,
// only look-alikes, so each is reported at its declaration in the header.
#include "tools/style_matchers/door_defined_in_tu_bad.h"
#include "tools/style_matchers/testonly/door_defined_in_tu_elsewhere.h"

#include "absl/status/status.h"

namespace dcfs {

namespace door_tu_other {

absl::Status DefinedInOther(int fd) {
  return fd < 0 ? absl::InvalidArgumentError("fd") : absl::OkStatus();
}

}  // namespace door_tu_other

namespace door_tu_bad {
namespace {

[[maybe_unused]] absl::Status HelperOnly(int fd) {
  return fd < 0 ? absl::InvalidArgumentError("fd") : absl::OkStatus();
}

}  // namespace

struct Look {
  static absl::Status MemberOnly(int fd) {
    return fd < 0 ? absl::InvalidArgumentError("fd") : absl::OkStatus();
  }
};

}  // namespace door_tu_bad
}  // namespace dcfs

using namespace dcfs::door_tu_bad;

[[maybe_unused]] static absl::Status DefinedAtGlobal(int fd) {
  return fd < 0 ? absl::InvalidArgumentError("fd") : absl::OkStatus();
}
