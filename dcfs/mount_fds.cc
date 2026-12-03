// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/mount_fds.h"

#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/device_id.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"

namespace dcfs {

absl::Status MountFds::Insert(DeviceId id, FileDescriptor fd) {
  auto [it, inserted] = fds_.try_emplace(id, std::move(fd));
  if (!inserted) {
    return AlreadyExistsErrorBuilder()
           << "MountFds already has an fd for " << id.ToString();
  }
  return absl::OkStatus();
}

absl::StatusOr<const FileDescriptor *absl_nonnull> MountFds::Get(
    const DeviceId &id) const {
  auto it = fds_.find(id);
  if (it == fds_.end()) {
    return NotFoundErrorBuilder() << "No mount fd for " << id.ToString();
  }
  return &it->second;
}

void MountFds::Erase(const DeviceId &id) { fds_.erase(id); }

std::vector<const FileDescriptor *absl_nonnull> MountFds::Fds() const {
  std::vector<const FileDescriptor *absl_nonnull> fds;
  fds.reserve(fds_.size());
  for (const auto &[id, fd] : fds_) fds.push_back(&fd);
  return fds;
}

}  // namespace dcfs
