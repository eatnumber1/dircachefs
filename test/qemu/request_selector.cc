// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/request_selector.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"

namespace dcfs {
namespace {

constexpr std::size_t kKindSelectorWords = 4;
constexpr std::size_t kDiskAt = 1;
constexpr std::size_t kKindAt = 2;
constexpr std::size_t kOrdinalAt = 3;

std::string_view KindName(RequestKind kind) {
  switch (kind) {
    case RequestKind::kRead:
      return "read";
    case RequestKind::kWrite:
      return "write";
    case RequestKind::kFlush:
      return "flush";
    case RequestKind::kOther:
      break;
  }
  return "other";
}

}  // namespace

std::string RequestSelector::ToString() const {
  if (!by_kind) return absl::StrCat("request ", number);
  return absl::StrCat("disk ", disk, " ", KindName(kind), " ", number);
}

absl::StatusOr<std::optional<RequestSelector>> ParseRequestSelector(
    std::span<const std::string_view> words, std::size_t &at,
    std::optional<std::size_t> disk_count) {
  if (at >= words.size()) return std::nullopt;
  std::uint64_t number = 0;
  if (words[at] != "disk") {
    if (!absl::SimpleAtoi(words[at], &number)) return std::nullopt;
    ++at;
    return RequestSelector::Global(number);
  }
  if (words.size() - at < kKindSelectorWords) return std::nullopt;
  std::uint64_t disk = 0;
  if (!absl::SimpleAtoi(words[at + kDiskAt], &disk) ||
      !absl::SimpleAtoi(words[at + kOrdinalAt], &number)) {
    return std::nullopt;
  }
  std::string_view kind_word = words[at + kKindAt];
  RequestKind kind = RequestKind::kOther;
  if (kind_word == "read") {
    kind = RequestKind::kRead;
  } else if (kind_word == "write") {
    kind = RequestKind::kWrite;
  } else if (kind_word == "flush") {
    kind = RequestKind::kFlush;
  } else if (kind_word == "fua") {
    return absl::InvalidArgumentError(
        "there is no `fua` request: virtio-blk has no FUA, so the guest's "
        "block layer sends a FUA write as a write and then a flush; name "
        "those as `write` and `flush`");
  } else {
    return absl::InvalidArgumentError(absl::StrCat(
        "unknown request kind '", kind_word, "': want read, write or flush"));
  }
  if (disk_count.has_value() && disk >= *disk_count) {
    return absl::InvalidArgumentError(absl::StrCat(
        "disk ", disk, " does not exist: the run has ", *disk_count, " disks"));
  }
  at += kKindSelectorWords;
  return RequestSelector::OfKind(disk, kind, number);
}

}  // namespace dcfs
