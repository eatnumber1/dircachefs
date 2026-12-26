// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/instance_lock.h"

#include <sys/file.h>

#include <cerrno>
#include <optional>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/syscalls_flock.h"

namespace dcfs {

absl::StatusOr<std::optional<InstanceLock>> InstanceLock::TryAcquire(
    FileDescriptor cache_file) {
  if (absl::Status locked = syscalls::flock(cache_file, LOCK_EX | LOCK_NB);
      !locked.ok()) {
    if (StatusToErrno(locked) == EWOULDBLOCK) return std::nullopt;
    // ENOLCK: the kernel had no memory for the lock (flock(2)).
    return locked;
  }
  return InstanceLock(std::move(cache_file));
}

absl::Status InstanceLock::Release() && { return fd_.Close(); }

}  // namespace dcfs
