// Known-bad input of thin_syscall_twin.query: code that is not the door layer
// calling a thin dcfs::syscalls function that has a Backing* twin, so
// the call passes no backing door.
#include <cstddef>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

namespace syscalls {

absl::Status fsync(int fd);
absl::StatusOr<size_t> read(int fd, void *buf, size_t count);
// A definition: an implicit instantiation of a template that has none is
// -Wundefined-func-template.
absl::StatusOr<int> ioctl(int, unsigned long, auto &&...) { return 0; }

}  // namespace syscalls

absl::Status SyncIt(int fd) {
  return syscalls::fsync(fd);  // HIT
}

size_t ReadIt(int fd, char *buf) {
  absl::StatusOr<size_t> n = syscalls::read(fd, buf, 16);  // HIT
  return n.ok() ? *n : 0;
}

int IoctlIt(int fd) {
  int value = 0;
  return syscalls::ioctl(fd, 1UL, &value).ok() ? value : -1;  // HIT
}

namespace backing {

// The exemption is by file and by namespace: outside the door layer's files a
// function of a nested namespace (backing, the doors' retired one) has no
// door either.
absl::Status Sneaky(int fd) {
  return syscalls::fsync(fd);  // HIT
}

}  // namespace backing

}  // namespace dcfs
