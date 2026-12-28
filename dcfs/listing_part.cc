// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/listing_part.h"

#include <dirent.h>
#include <linux/limits.h>

#include <cstddef>
#include <cstdint>
#include <utility>

#include "absl/functional/function_ref.h"

namespace dcfs {

bool PartReading::ReadsOn(size_t got) {
  // "." and ".." take three words each. A part that may be only those has no
  // name to give, so the request reads on.
  constexpr size_t kDotsBytes = 6 * sizeof(uint64_t);
  constexpr size_t kLongestRecord =
      offsetof(struct dirent64, d_name) + NAME_MAX + 1;
  if (got == 0) {
    may_have_more_ = false;
    return false;
  }
  bytes_ += got;
  if (bytes_ <= kDotsBytes) return true;
  if (alone_ || std::exchange(read_on_, true)) return false;
  return kDirentBufferBytes - got >= kLongestRecord;
}

size_t NamesToProbe(size_t unknown, size_t room,
                    absl::FunctionRef<size_t(size_t)> entry_size) {
  size_t names = 0;
  while (names < unknown && names < kProbesOfOneRequest) {
    size_t size = entry_size(names);
    if (size > room) break;
    room -= size;
    ++names;
  }
  return names;
}

RowOfNameMet RowOf(const NameMet &name) {
  if (name.is_boundary || name.leads_to == name.ino) {
    return RowOfNameMet::kStays;
  }
  if (name.may_be_hidden || name.may_be_the_clients) {
    return RowOfNameMet::kUnknown;
  }
  return RowOfNameMet::kListed;
}

}  // namespace dcfs
