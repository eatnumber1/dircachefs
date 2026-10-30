// SPDX-License-Identifier: MIT
#include "third_party/debian/lane_rootfs_events.h"

namespace dcfs::lane_rootfs {

Events &NoEvents() {
  static Events none;
  return none;
}

}  // namespace dcfs::lane_rootfs
