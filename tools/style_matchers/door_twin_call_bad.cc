// Known-bad input of door_twin_call.query: the calls of a thin dcfs::syscalls
// function made inside a function of a named namespace of a door-layer file
// (dcfs::backing or flat dcfs: the file, not the namespace's name, makes it a
// door), however the function is declared: inline, another return type, a
// wrapped return line. Each is the twin whose thin name
// thin_syscall_twin.query must list.
#include <cstddef>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

namespace syscalls {

absl::Status fsync(int fd);
absl::Status fdatasync(int fd);
absl::StatusOr<size_t> pread(int fd, void *buf, size_t count, long offset);

}  // namespace syscalls

namespace backing {

absl::Status FsyncThroughDoor(int fd) {
  return syscalls::fsync(fd);  // HIT
}

inline absl::Status Fdatasync(int fd) {
  return syscalls::fdatasync(fd);  // HIT
}

absl::StatusOr<size_t>
Pread(int fd, void *buf, size_t count, long offset) {
  return
      syscalls::pread(fd, buf, count, offset);  // HIT
}

}  // namespace backing

absl::Status Fsync(int fd) {
  return syscalls::fsync(fd);  // HIT
}

// A function of a named namespace nested in dcfs is a door function too.
namespace other_layer {

absl::Status Fdatasync(int fd) {
  return syscalls::fdatasync(fd);  // HIT
}

}  // namespace other_layer

}  // namespace dcfs
