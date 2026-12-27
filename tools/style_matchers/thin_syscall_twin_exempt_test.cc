// Known-good input of thin_syscall_twin.query for a file the matcher exempts
// by name (dcfs/clone_namespace.cc: every call in it is on the process's own
// mount namespace or /proc): the query's file pattern names this fixture, so
// the thin call that has a twin is not reported here, in a function of the
// flat namespace or an anonymous one.
#include "absl/status/status.h"

namespace bedrock {

namespace syscalls {

absl::Status fsync(int fd);

}  // namespace syscalls

// The names are this fixture's own: the fixtures link into one library.
absl::Status ExemptFsyncFlat(int fd) { return syscalls::fsync(fd); }

namespace {

absl::Status ExemptFsyncInternal(int fd) { return syscalls::fsync(fd); }

}  // namespace

absl::Status ExemptFsyncViaInternal(int fd) { return ExemptFsyncInternal(fd); }

}  // namespace bedrock
