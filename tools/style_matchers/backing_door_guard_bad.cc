// Known-bad input of backing_door_guard.query: a door-guarded function (in
// dcfs::backing, in a file the matcher reads as backing_syscalls's) that
// makes its syscall without passing the backing door, next to a thin wrapper
// in dcfs::syscalls, which has no door to pass.
#include <unistd.h>

#include "absl/status/status.h"

namespace dcfs {

absl::Status BackingDoor();

namespace syscalls {

absl::Status fsync(int fd) {
  if (::fsync(fd) == -1) return absl::InternalError("fsync");
  return absl::OkStatus();
}

}  // namespace syscalls

namespace backing {

absl::Status Fsync(int fd) {  // HIT
  return syscalls::fsync(fd);
}

}  // namespace backing
}  // namespace dcfs
