// Known-good input of thin_syscall_twin.query: calls of the door-guarded
// dcfs::backing functions, of a thin dcfs::syscalls function that has no
// backing twin, and of a function of another namespace with a twin's name.
#include <cstddef>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

namespace syscalls {

absl::Status fsync(int fd);
absl::Status unlink(int fd);

}  // namespace syscalls

namespace backing {

absl::Status Fsync(int fd);

}  // namespace backing

namespace other {

absl::Status fsync(int fd);

}  // namespace other

absl::Status SyncThroughTheTwin(int fd) {
  absl::Status status = backing::Fsync(fd);
  status.Update(syscalls::unlink(fd));
  status.Update(other::fsync(fd));
  return status;
}

}  // namespace dcfs
