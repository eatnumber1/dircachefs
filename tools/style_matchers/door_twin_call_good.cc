// Known-good input of door_twin_call.query: calls of a dcfs::syscalls
// function outside a door function (in a member function and in a function of
// internal linkage, which thin_syscall_twin reports), a call of a non-syscalls
// function inside a door function, and a call of a door function by another.
#include "absl/status/status.h"

namespace dcfs {

namespace syscalls {

absl::Status fsync(int fd);

}  // namespace syscalls

namespace other {

absl::Status Helper(int fd);

}  // namespace other

namespace backing {

absl::Status Fsync(int fd);

absl::Status Both(int fd) {
  absl::Status status = other::Helper(fd);
  status.Update(Fsync(fd));
  return status;
}

}  // namespace backing

struct NotADoor {
  static absl::Status Sync(int fd) { return syscalls::fsync(fd); }
};

namespace {

[[maybe_unused]] absl::Status SyncInside(int fd) { return syscalls::fsync(fd); }

}  // namespace

}  // namespace dcfs
