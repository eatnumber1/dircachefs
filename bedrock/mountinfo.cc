// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/mountinfo.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string_view>
#include <vector>

#include "absl/strings/str_split.h"

namespace bedrock {

std::optional<MountinfoLine> ParseMountinfoLine(std::string_view line) {
  constexpr size_t kDevice = 2;
  constexpr size_t kMountPoint = 4;
  constexpr size_t kMountOptions = 5;
  constexpr size_t kFixedFields = 6;
  // From the "-".
  constexpr ptrdiff_t kType = 1;
  constexpr ptrdiff_t kSource = 2;
  constexpr ptrdiff_t kSuperblockOptions = 3;
  // An empty field is a field: a source may be empty.
  std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
  if (fields.size() < kFixedFields) return std::nullopt;
  auto separator = std::find(fields.begin() + kFixedFields, fields.end(), "-");
  if (fields.end() - separator <= kSuperblockOptions) return std::nullopt;
  return MountinfoLine{.mount_id = fields[0],
                       .device = fields[kDevice],
                       .mount_point = fields[kMountPoint],
                       .mount_options = fields[kMountOptions],
                       .type = separator[kType],
                       .source = separator[kSource],
                       .superblock_options = separator[kSuperblockOptions]};
}

}  // namespace bedrock
