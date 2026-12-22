// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/fuse_mount.h"

#include <sys/types.h>

#include <span>
#include <string>
#include <string_view>

namespace dcfs {

// Not yet: libfuse still mounts (F440 slice f's next commit).
std::string FuseMountData(std::span<const std::string> /*options*/,
                          std::string_view /*device_option*/, uid_t /*user*/,
                          gid_t /*group*/) {
  return "";
}

}  // namespace dcfs
