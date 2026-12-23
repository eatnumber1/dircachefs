// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The walk over what getdents64(2) wrote into a buffer: records of
// linux_dirent64 (dcfs/syscalls.h), each d_reclen bytes, the name NUL
// terminated at the end of the fixed head. One walk, so that no caller steps
// a pointer through the buffer or casts it to the record: the head is copied
// out (dcfs/span_of.h).
#ifndef DCFS_DIRENTS_H_
#define DCFS_DIRENTS_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "dcfs/span_of.h"
#include "dcfs/syscalls.h"

namespace dcfs {

// Calls `visit(name)` for the name of each record of `records` (the bytes
// getdents64 returned) except "." and "..". A record whose length cannot be
// right (shorter than its head, or past the end of the buffer) ends the walk.
template <typename Visit>
void ForEachDirentName(std::span<const char> records, Visit visit) {
  constexpr size_t kReclenAt = offsetof(syscalls::linux_dirent64, d_reclen);
  constexpr size_t kNameAt = offsetof(syscalls::linux_dirent64, d_name);
  while (records.size() > kNameAt) {
    size_t reclen = Load<uint16_t>(records.subspan(kReclenAt));
    if (reclen <= kNameAt || reclen > records.size()) return;
    std::span<const char> field = records.subspan(kNameAt, reclen - kNameAt);
    std::string_view name(field.begin(), std::ranges::find(field, '\0'));
    if (name != "." && name != "..") visit(name);
    records = records.subspan(reclen);
  }
}

}  // namespace dcfs

#endif  // DCFS_DIRENTS_H_
