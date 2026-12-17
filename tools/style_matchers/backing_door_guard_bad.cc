// Known-bad input of backing_door_guard.query: door-guarded functions (of a
// named namespace, in a file the matcher reads as backing_syscalls's) that
// make their syscall without passing the backing door, next to a thin wrapper
// in dcfs::syscalls, which has no door to pass. The file, not the namespace's
// name, makes a function a door: one of dcfs::backing and one of flat dcfs.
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

absl::Status Fdatasync(int fd) {  // HIT
  return syscalls::fsync(fd);
}

// Linkage does not matter: a `static` function of a named namespace is a door.
[[maybe_unused]] static absl::Status Syncfs(int fd) {  // HIT
  return syscalls::fsync(fd);
}

// Nor does which named namespace: one nested in dcfs is a door's too.
namespace other_layer {

absl::Status Fsync(int fd) {  // HIT
  return syscalls::fsync(fd);
}

}  // namespace other_layer

}  // namespace dcfs
