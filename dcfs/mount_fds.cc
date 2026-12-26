// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/mount_fds.h"

#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"

namespace dcfs {

absl::StatusOr<const FileDescriptor *absl_nonnull> MountFds::Get() const {
  if (!source_.valid()) {
    return NotFoundErrorBuilder()
           << "The start has not set the source's mount fd";
  }
  return &source_;
}

absl::StatusOr<const FileDescriptor *absl_nonnull> MountFds::GetNoAtime()
    const {
  if (!no_atime_.valid()) {
    return NotFoundErrorBuilder()
           << "The start has not set the mount fd that moves no access time";
  }
  return &no_atime_;
}

std::vector<const FileDescriptor *absl_nonnull> MountFds::Fds() const {
  if (!source_.valid()) return {};
  return {&source_};
}

}  // namespace dcfs
