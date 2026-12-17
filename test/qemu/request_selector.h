// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which disk request a time-travel=ext schedule rule means (row F1540): `N`,
// the Nth request the guest submits since boot across all disks (from 0), or
// `disk D KIND K`, the Kth request of that kind (read, write or flush) on disk
// D since boot (from 0). The second form does not shift when an unrelated
// request appears before it, which the first does.
#ifndef TEST_QEMU_REQUEST_SELECTOR_H_
#define TEST_QEMU_REQUEST_SELECTOR_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/hash/hash.h"
#include "absl/status/statusor.h"

namespace dcfs {

// The kinds of request a selector counts. kOther (GET_ID, unsupported types,
// a malformed chain) is counted only in the global index. There is no FUA
// kind: virtio_blk.c (Linux 6.18) maps only REQ_OP_FLUSH to
// VIRTIO_BLK_T_FLUSH and never sets BLK_FEAT_FUA, so a FUA write reaches the
// device as a write and then a flush, which `write` and `flush` name.
enum class RequestKind { kRead, kWrite, kFlush, kOther };

// "read", "write", "flush" or "other": the word a rule and a log line use.
std::string_view KindName(RequestKind kind);

struct RequestSelector {
  static RequestSelector Global(std::uint64_t index) {
    return {.by_kind = false,
            .disk = 0,
            .kind = RequestKind::kOther,
            .number = index};
  }
  static RequestSelector OfKind(std::size_t disk, RequestKind kind,
                                std::uint64_t ordinal) {
    return {.by_kind = true, .disk = disk, .kind = kind, .number = ordinal};
  }

  // The form the rule was written in: `request N` or `disk D KIND K`.
  std::string ToString() const;

  bool operator==(const RequestSelector &) const = default;
  template <typename H>
  friend H AbslHashValue(H state, const RequestSelector &selector) {
    return H::combine(std::move(state), selector.by_kind, selector.disk,
                      selector.kind, selector.number);
  }

  bool by_kind;
  std::size_t disk;
  RequestKind kind;
  std::uint64_t number;
};

// The selector that starts at words[at], and `at` moved past it. An empty
// optional: the words are not shaped like a selector (the caller names the
// shape it wanted). InvalidArgument for a selector of the right shape that
// cannot be: an unknown kind, or, when `disk_count` is known, a disk at or
// past it.
absl::StatusOr<std::optional<RequestSelector>> ParseRequestSelector(
    std::span<const std::string_view> words, std::size_t &at,
    std::optional<std::size_t> disk_count);

}  // namespace dcfs

#endif  // TEST_QEMU_REQUEST_SELECTOR_H_
