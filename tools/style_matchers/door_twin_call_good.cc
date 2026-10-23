// Known-good input of door_twin_call.query: a call of a dcfs::syscalls
// function outside dcfs::backing, a call of a non-syscalls function inside
// it, and a call of a dcfs::backing function by another.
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

absl::Status SyncOutside(int fd) { return syscalls::fsync(fd); }

}  // namespace dcfs
