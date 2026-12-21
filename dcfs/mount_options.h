// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_MOUNT_OPTIONS_H_
#define DCFS_MOUNT_OPTIONS_H_

#include <span>
#include <string>
#include <string_view>

#include "absl/algorithm/container.h"

namespace dcfs {

// The mount option dcfs requires: the kernel checks permissions itself,
// from the attributes dcfs reported (docs/design.md, "Caller credentials").
inline constexpr std::string_view kDefaultPermissions = "default_permissions";
// The one that lets users other than the mounter (root) reach the mount.
inline constexpr std::string_view kAllowOther = "allow_other";

// Whether `options` (one option to an element, as main.cc gives them to
// libfuse) has default_permissions: what DirCacheFS::Init checks of the mount
// it is given.
inline bool HasDefaultPermissions(std::span<const std::string> options) {
  return absl::c_linear_search(options, kDefaultPermissions);
}

}  // namespace dcfs

#endif  // DCFS_MOUNT_OPTIONS_H_
