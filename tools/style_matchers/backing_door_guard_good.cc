// Known-good input of backing_door_guard.query: door-guarded functions whose
// bodies pass the backing door before their syscall (one of dcfs::backing, one
// of flat dcfs), a thin wrapper in dcfs::syscalls, which needs no door, and
// functions that are no door: a member function, a function of internal
// linkage and a lambda (their thin calls are thin_syscall_twin's).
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

absl::Status Syncfs(int fd) {
  if (absl::Status door = BackingDoor(); !door.ok()) return door;
  auto plus_one = [](int x) { return x + 1; };
  return syscalls::fdatasync(plus_one(fd) - 1);
}

namespace other_layer {

absl::Status FdatasyncNested(int fd) {
  if (absl::Status door = BackingDoor(); !door.ok()) return door;
  return syscalls::fdatasync(fd);
}

}  // namespace other_layer

struct NotAWrapper {
  static int PlusOne(int x) { return x + 1; }
};

namespace {

[[maybe_unused]] int Twice(int x) { return 2 * x; }

}  // namespace

}  // namespace dcfs
