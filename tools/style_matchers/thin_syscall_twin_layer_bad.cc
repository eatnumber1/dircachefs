// Known-bad input of thin_syscall_twin.query, in a file the matcher reads as
// a Backing*-layer file (backing_syscalls.{h,cc}): there only a Backing*
// function, one of a named namespace (flat dcfs or a nested one), may call a
// thin function that has a twin. A member function or a function of internal
// linkage of the same file is none.
#include "absl/status/status.h"

namespace bedrock {

namespace syscalls {

absl::Status fsync(int fd);

}  // namespace syscalls

absl::Status FsyncFlat(int fd) { return syscalls::fsync(fd); }

// A function of a named namespace nested in dcfs: its thin call is exempt.
namespace other_layer {

absl::Status FsyncNested(int fd) { return syscalls::fsync(fd); }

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

}  // namespace bedrock
