// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/release/versions.h"

#include <string_view>

namespace dcfs {

bool VersionsAgree(std::string_view module_version,
                   std::string_view dcfs_version) {
  constexpr std::string_view kDev = "-dev";
  if (module_version.empty()) return false;
  if (dcfs_version.size() > kDev.size() && dcfs_version.ends_with(kDev)) {
    dcfs_version.remove_suffix(kDev.size());
  }
  return module_version == dcfs_version;
}

}  // namespace dcfs
