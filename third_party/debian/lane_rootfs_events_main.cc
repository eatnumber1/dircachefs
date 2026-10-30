// SPDX-License-Identifier: MIT
// The production program's events: none (lane_rootfs_events.h). The testonly
// program links testonly/lane_rootfs_recorder.cc instead.
#include <memory>
#include <string>

#include "absl/status/statusor.h"
#include "third_party/debian/lane_rootfs_events.h"

namespace dcfs::lane_rootfs {

absl::StatusOr<std::unique_ptr<Events>> MainEvents(
    const std::string & /*cache_root*/) {
  return std::make_unique<Events>();
}

}  // namespace dcfs::lane_rootfs
