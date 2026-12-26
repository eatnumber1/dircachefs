// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_SYSCALLS_FLOCK_H_
#define DCFS_SYSCALLS_FLOCK_H_

// flock(2), apart from the other process-local wrappers (syscalls.h) so that
// who takes a flock is a golden of the build graph: //dcfs:flock_users against
// dcfs/flock_users.txt (//tools:flock_users_test). A cache database is locked
// only through dcfs/instance_lock.h; the umount helper's lock files in
// /run/dcfs are the only other flock dcfs takes.

#include "absl/status/status.h"
#include "bedrock/fd.h"

namespace dcfs::syscalls {

absl::Status flock(const FileDescriptor &fd, int operation);

}  // namespace dcfs::syscalls

#endif  // DCFS_SYSCALLS_FLOCK_H_
