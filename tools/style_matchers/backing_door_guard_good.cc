// Known-good input of backing_door_guard.query: a door-guarded function whose
// body passes the backing door before its syscall, a thin wrapper in
// dcfs::syscalls, which needs no door, and a function outside dcfs::backing.
#include <unistd.h>

#include "absl/status/status.h"

namespace dcfs {

absl::Status BackingDoor();

namespace syscalls {

absl::Status fdatasync(int fd) {
  if (::fdatasync(fd) == -1) return absl::InternalError("fdatasync");
  return absl::OkStatus();
}

}  // namespace syscalls

namespace backing {

absl::Status Fdatasync(int fd) {
  if (absl::Status door = BackingDoor(); !door.ok()) return door;
  return syscalls::fdatasync(fd);
}

}  // namespace backing

int NotAWrapper(int x) { return x + 1; }

}  // namespace dcfs
