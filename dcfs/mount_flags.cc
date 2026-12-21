// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/mount_flags.h"

#include <sys/statvfs.h>

#include <string>
#include <vector>

namespace dcfs {

MountFlags MountFlagsOf(const struct statvfs &) { return {}; }

std::vector<std::string> LibfuseMountFlags(const MountFlags &) {
  return {"nosuid", "nodev"};
}

}  // namespace dcfs
