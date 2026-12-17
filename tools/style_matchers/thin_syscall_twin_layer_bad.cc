// Known-bad input of thin_syscall_twin.query, in a file the matcher reads as
// a door-layer file (backing_syscalls.{h,cc}): there only a door function, one
// of a named namespace (dcfs::backing or flat dcfs: backing_door_guard.query
// holds each to the door), may call a thin function that has a twin. A member
// function or a function of internal linkage of the same file is no door.
#include "absl/status/status.h"

namespace dcfs {

absl::Status BackingDoor();

namespace syscalls {

absl::Status fsync(int fd);

}  // namespace syscalls

namespace backing {

absl::Status FsyncInTheLayer(int fd) { return syscalls::fsync(fd); }

}  // namespace backing

absl::Status FsyncFlat(int fd) {
  if (absl::Status door = BackingDoor(); !door.ok()) return door;
  return syscalls::fsync(fd);
}

// A door of a named namespace nested in dcfs: its thin call is exempt.
namespace other_layer {

absl::Status FsyncNested(int fd) {
  if (absl::Status door = BackingDoor(); !door.ok()) return door;
  return syscalls::fsync(fd);
}

}  // namespace other_layer

struct Helper {
  static absl::Status Sync(int fd) {
    return syscalls::fsync(fd);  // HIT
  }
};

namespace {

[[maybe_unused]] absl::Status SyncInside(int fd) {
  return syscalls::fsync(fd);  // HIT
}

}  // namespace

}  // namespace dcfs
