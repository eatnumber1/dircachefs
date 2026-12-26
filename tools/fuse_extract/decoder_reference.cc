// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/decoder_reference.h"

#include <linux/fuse.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"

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

// Where each field a row counts a payload by lies in its struct: 32 bits of the
// UAPI's, by the names a row has.
constexpr std::array<std::pair<std::string_view, size_t>, 7> kCounts = {
    {{"fuse_batch_forget_in.count", offsetof(fuse_batch_forget_in, count)},
     {"fuse_setxattr_in.size", offsetof(fuse_setxattr_in, size)},
     {"fuse_getxattr_in.size", offsetof(fuse_getxattr_in, size)},
     {"fuse_read_in.size", offsetof(fuse_read_in, size)},
     {"fuse_write_in.size", offsetof(fuse_write_in, size)},
     {"fuse_ioctl_in.in_size", offsetof(fuse_ioctl_in, in_size)},
     {"fuse_ioctl_in.out_size", offsetof(fuse_ioctl_in, out_size)}}};

// The payload `item` is, when it is one a field of `first` counts.
std::optional<RowItem> PayloadOf(std::string_view item, const RowItem &first) {
  constexpr std::string_view kHead = "bytes[len == arg0.";
  if (!item.starts_with(kHead) || !item.ends_with(']')) {
    return std::nullopt;
  }
  item.remove_prefix(kHead.size());
  item.remove_suffix(1);
  size_t each = 1;
  size_t times = item.find('*');
  if (times != std::string_view::npos &&
      (!absl::SimpleAtoi(item.substr(times + 1), &each) || each == 0)) {
    return std::nullopt;
  }
  std::optional<RowItem> payload =
      PayloadCountedBy(item.substr(0, times), first);
  if (payload.has_value()) {
    payload->size = each;
  }
  return payload;
}

// The item of `text`, which starts with `head`, in a message whose first item
// is `first`; nothing for one this reading does not know.
std::optional<RowItem> ReadItem(std::string_view text, std::string_view head,
                                const RowItem &first) {
  size_t size = 0;
  if (absl::SimpleAtoi(head, &size)) {
    return RowItem{.kind = RowItemKind::kStruct, .size = size};
  }
  if (head == "cstr" || head == "nul") {
    return RowItem{.kind = RowItemKind::kString};
  }
  if (head == "ext") {
    return RowItem{.kind = RowItemKind::kExtension};
  }
  if (head == "any") {
    return RowItem{.kind = RowItemKind::kUnsaid};
  }
  return PayloadOf(text, first);
}

// The items of `text`, a payload's counted by `first`, the first item of the
// request; by the first of `text` where it is the request.
absl::StatusOr<RowShape> ParseItems(std::string_view text,
                                    std::optional<RowItem> first) {
  RowShape shape;
  if (text == "-") {
    return shape;
  }
  bool open = false;  // after a string's bytes, before its NUL
  for (std::string_view item : Split(text)) {
    std::string_view head = item.substr(0, item.find('['));
    if ((head == "nul") != open) {
      return absl::InvalidArgumentError(
          absl::StrCat("a string's bytes or its NUL alone, at: `", item, "`"));
    }
    open = head == "chars";
    if (open) {
      continue;
    }
    std::optional<RowItem> read =
        ReadItem(item, head, first.value_or(RowItem{}));
    if (!read.has_value()) {
      return absl::InvalidArgumentError(
          absl::StrCat("an item this reading does not know: `", item, "`"));
    }
    // A struct of no size is nothing on the wire.
    if (*read != RowItem{}) {
      shape.items.push_back(*read);
      first = first.value_or(*read);
    }
  }
  if (open) {
    return absl::InvalidArgumentError(
        absl::StrCat("a string without its NUL: ", text));
  }
  return shape;
}

// Where `item` lies in `args` from `at` on, a string's NUL left out; nothing
// when it does not fit.
std::optional<RowPart> PlaceItem(const RowItem &item, std::string_view args,
                                 size_t at) {
  if (item.kind == RowItemKind::kString) {
    size_t nul = args.find('\0', at);
    if (nul == std::string_view::npos) {
      return std::nullopt;
    }
    return RowPart{.offset = at, .size = nul - at};
  }
  size_t left = args.size() - at;
  size_t size = item.size;
  if (item.kind == RowItemKind::kPayload) {
    // It comes after the struct that counts it, which is there.
    std::optional<size_t> counted = PayloadSize(item, args);
    if (!counted.has_value()) {
      return std::nullopt;
    }
    size = *counted;
  } else if (item.kind == RowItemKind::kExtension) {
    size = std::max<size_t>(left, 1);
  }
  if (size > left) {
    return std::nullopt;
  }
  return RowPart{.offset = at, .size = size};
}

}  // namespace

absl::StatusOr<RowShape> ParseRowShape(std::string_view in) {
  absl::StatusOr<RowShape> shape = ParseItems(in, std::nullopt);
  if (shape.ok() && std::ranges::any_of(shape->items, [](const RowItem &item) {
        return item.kind == RowItemKind::kUnsaid;
      })) {
    shape = absl::InvalidArgumentError(
        absl::StrCat("a request with an item of no size: ", in));
  }
  return shape;
}

absl::StatusOr<RowShape> ParseReplyShape(std::string_view out,
                                         const RowShape &request) {
  return ParseItems(out,
                    request.items.empty() ? RowItem{} : request.items.front());
}

std::optional<RowItem> PayloadCountedBy(std::string_view field,
                                        const RowItem &first) {
  for (const auto &[name, offset] : kCounts) {
    if (field == name && first.kind == RowItemKind::kStruct &&
        offset + sizeof(uint32_t) <= first.size) {
      return RowItem{
          .kind = RowItemKind::kPayload, .size = 1, .count_at = offset};
    }
  }
  return std::nullopt;
}

std::optional<size_t> PayloadSize(const RowItem &payload,
                                  std::string_view args) {
  if (payload.count_at > args.size() ||
      args.size() - payload.count_at < sizeof(uint32_t)) {
    return std::nullopt;
  }
  return size_t{Load<uint32_t>(
             std::span<const char>(args).subspan(payload.count_at))} *
         payload.size;
}

std::optional<RowLayout> PlaceInRow(const RowShape &shape,
                                    std::string_view args) {
  RowLayout layout;
  layout.reserve(shape.items.size());
  size_t at = 0;
  for (const RowItem &item : shape.items) {
    std::optional<RowPart> part = PlaceItem(item, args, at);
    if (!part.has_value()) {
      return std::nullopt;
    }
    layout.push_back(*part);
    at += part->size + (item.kind == RowItemKind::kString ? 1 : 0);
  }
  bool may_have_grown =
      shape.items.empty() || shape.items.back().kind == RowItemKind::kStruct;
  if (!may_have_grown && at != args.size()) {
    return std::nullopt;
  }
  return layout;
}

}  // namespace dcfs
