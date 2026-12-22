// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/op_compare.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

std::vector<std::string> OpCompareRows(std::span<const std::string>) {
  return {};
}

std::string OpChanges(std::string_view, std::string_view) { return ""; }

}  // namespace dcfs
