// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "fusewire/fuse_mount.h"

#include <sys/stat.h>
#include <sys/types.h>

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"

namespace dcfs {

std::string FuseMountData(std::span<const std::string> options,
                          std::string_view device_option, uid_t user,
                          gid_t group) {
  std::vector<std::string> data(options.begin(), options.end());
  data.emplace_back(device_option);
  // The root is a directory: libfuse's stat of the mount point gave its
  // type in octal (lib/mount.c: "rootmode=%o", st_mode & S_IFMT).
  data.push_back(absl::StrFormat("rootmode=%o", S_IFDIR));
  data.push_back(absl::StrCat("user_id=", user));
  data.push_back(absl::StrCat("group_id=", group));
  return absl::StrJoin(data, ",");
}

}  // namespace dcfs
