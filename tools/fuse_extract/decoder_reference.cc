// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/decoder_reference.h"

#include <cstddef>
#include <optional>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"

namespace dcfs {
namespace {

// The text of `in` cut at its `;`, but not inside brackets.
std::vector<std::string_view> Split(std::string_view in) {
  std::vector<std::string_view> items;
  int depth = 0;
  size_t start = 0;
  for (size_t i = 0; i < in.size(); ++i) {
    if (in[i] == '[') {
      ++depth;
    } else if (in[i] == ']') {
      --depth;
    } else if (in[i] == ';' && depth == 0) {
      items.push_back(in.substr(start, i - start));
      start = i + 1;
    }
  }
  items.push_back(in.substr(start));
  return items;
}

}  // namespace

absl::StatusOr<RowShape> ParseRowShape(std::string_view in) {
  RowShape shape;
  if (in == "-") {
    return shape;
  }
  for (std::string_view item : Split(in)) {
    std::string_view head = item.substr(0, item.find('['));
    size_t size = 0;
    if (head == "cstr") {
      shape.items.push_back({.kind = RowItemKind::kString});
    } else if (absl::SimpleAtoi(head, &size)) {
      if (size != 0) {
        shape.items.push_back({.kind = RowItemKind::kStruct, .size = size});
      }
    } else {
      return absl::InvalidArgumentError(
          absl::StrCat("an item this reading does not know: `", item, "`"));
    }
  }
  return shape;
}

std::optional<RowLayout> PlaceInRow(const RowShape &shape,
                                    std::string_view args) {
  RowLayout layout;
  size_t at = 0;
  for (const RowItem &item : shape.items) {
    if (item.kind == RowItemKind::kStruct) {
      if (args.size() - at < item.size) {
        return std::nullopt;
      }
      layout.push_back({.offset = at, .size = item.size});
      at += item.size;
    } else {
      size_t nul = args.find('\0', at);
      if (nul == std::string_view::npos) {
        return std::nullopt;
      }
      layout.push_back({.offset = at, .size = nul - at});
      at = nul + 1;
    }
  }
  bool may_have_grown =
      shape.items.empty() || shape.items.back().kind == RowItemKind::kStruct;
  if (!may_have_grown && at != args.size()) {
    return std::nullopt;
  }
  return layout;
}

}  // namespace dcfs
