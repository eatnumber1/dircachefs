// Known-good input of door_twin_call.query: calls of a bedrock::syscalls
// function outside a Backing* function (in a member function and in a function
// of internal linkage, which thin_syscall_twin reports), a call of a
// non-syscalls function inside a Backing* function, and a call of a Backing*
// function by another.
#include "absl/status/status.h"

namespace bedrock {

namespace syscalls {

absl::Status fsync(int fd);

}  // namespace syscalls

namespace other {

absl::Status Helper(int fd);

}  // namespace other

absl::Status BackingFsync(int fd);

absl::Status Both(int fd) {
  absl::Status status = other::Helper(fd);
  status.Update(BackingFsync(fd));
  return status;
}

struct NotAWrapper {
  static absl::Status Sync(int fd) { return syscalls::fsync(fd); }
};

namespace {

[[maybe_unused]] absl::Status SyncInside(int fd) { return syscalls::fsync(fd); }

}  // namespace

}  // namespace bedrock
