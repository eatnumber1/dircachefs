// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/mount_flags.h"

#include <sys/statvfs.h>

#include <string>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

MountFlags MountFlagsOf(const struct statvfs &vfs) {
  return {.nosuid = (vfs.f_flag & ST_NOSUID) != 0,
          .nodev = (vfs.f_flag & ST_NODEV) != 0,
          .noexec = (vfs.f_flag & ST_NOEXEC) != 0};
}

absl::StatusOr<MountFlags> ApplyRequest(const MountFlags &backing,
                                        const MountFlagRequest &) {
  return backing;
}

std::vector<std::string> LibfuseMountFlags(const MountFlags &flags) {
  return {flags.nosuid ? "nosuid" : "suid", flags.nodev ? "nodev" : "dev",
          flags.noexec ? "noexec" : "exec"};
}

}  // namespace dcfs
