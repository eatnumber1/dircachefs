// Known-bad input of door_twin_call.query: the calls of a thin
// bedrock::syscalls function made inside a function of a named namespace of a
// file of the Backing* layer ("door" in this matcher's name; flat dcfs or a
// nested namespace: the file, not the namespace's name, makes it one), however
// the function is declared: inline, another return type, a wrapped return line.
// Each is the twin whose thin name thin_syscall_twin.query must list.
#include <cstddef>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace bedrock {

namespace syscalls {

absl::Status fsync(int fd);
absl::Status fdatasync(int fd);
absl::StatusOr<size_t> pread(int fd, void *buf, size_t count, long offset);

}  // namespace syscalls

absl::Status BackingFsyncOnce(int fd) {
  return syscalls::fsync(fd);  // HIT
}

inline absl::Status BackingFdatasync(int fd) {
  return syscalls::fdatasync(fd);  // HIT
}

absl::StatusOr<size_t> BackingPread(int fd, void *buf, size_t count,
                                    long offset) {
  return syscalls::pread(fd, buf, count, offset);  // HIT
}

absl::Status Fsync(int fd) {
  return syscalls::fsync(fd);  // HIT
}

// A function of a named namespace nested in dcfs is a Backing* function too.
namespace other_layer {

absl::Status Fdatasync(int fd) {
  return syscalls::fdatasync(fd);  // HIT
}

}  // namespace other_layer

}  // namespace bedrock
