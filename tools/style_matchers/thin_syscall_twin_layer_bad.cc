// Known-bad input of thin_syscall_twin.query, in a file the matcher reads as
// a door-layer file (backing_syscalls.{h,cc}): there only a function of
// dcfs::backing may call a thin function that has a twin. Another function of
// the same file does not pass the backing door.
#include "absl/status/status.h"

namespace dcfs {

namespace syscalls {

absl::Status fsync(int fd);

}  // namespace syscalls

namespace backing {

absl::Status FsyncInTheLayer(int fd) { return syscalls::fsync(fd); }

}  // namespace backing

absl::Status Helper(int fd) {
  return syscalls::fsync(fd);  // HIT
}

}  // namespace dcfs
