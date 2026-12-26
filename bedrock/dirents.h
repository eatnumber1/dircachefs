// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The walk over what getdents64(2) wrote into a buffer: records of
// linux_dirent64 (bedrock/syscalls.h), each d_reclen bytes, the name NUL
// terminated at the end of the fixed head. One walk, so that no caller steps
// a pointer through the buffer or casts it to the record: the head is copied
// out (bedrock/span_of.h).
#ifndef BEDROCK_DIRENTS_H_
#define BEDROCK_DIRENTS_H_

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"

namespace dcfs {

// Calls `visit(ino, name)` for the d_ino and the name of each record of
// `records` (the bytes getdents64 returned) except "." and "..". EIO, dcfs's
// own (as fuse_wire.cc's for a malformed FUSE message), at bytes no kernel
// writes: too few for a record's head, a length that is shorter than the head
// or past the end, a name with no NUL. The names visited before them are then
// no whole listing, which the caller must not take for one.
template <typename Visit>
absl::Status ForEachDirent(std::span<const char> records, Visit visit) {
  constexpr size_t kInoAt = offsetof(syscalls::linux_dirent64, d_ino);
  constexpr size_t kReclenAt = offsetof(syscalls::linux_dirent64, d_reclen);
  constexpr size_t kNameAt = offsetof(syscalls::linux_dirent64, d_name);
  while (!records.empty()) {
    size_t reclen = records.size() > kNameAt
                        ? Load<uint16_t>(records.subspan(kReclenAt))
                        : 0;
    if (reclen <= kNameAt || reclen > records.size()) {
      return ProducedErrnoToStatus(
          EIO, absl::StrCat("getdents64: a record of ", reclen,
                            " bytes in the ", records.size(), " left"));
    }
    std::span<const char> rest = records.subspan(kNameAt, reclen - kNameAt);
    std::string_view field(rest.begin(), rest.end());
    size_t length = field.find('\0');
    if (length == std::string_view::npos) {
      return ProducedErrnoToStatus(EIO, "getdents64: a name without its NUL");
    }
    std::string_view name = field.substr(0, length);
    if (name != "." && name != "..") {
      visit(Load<uint64_t>(records.subspan(kInoAt)), name);
    }
    records = records.subspan(reclen);
  }
  return absl::OkStatus();
}

// As ForEachDirent, for the names alone: `visit(name)`.
template <typename Visit>
absl::Status ForEachDirentName(std::span<const char> records, Visit visit) {
  return ForEachDirent(
      records, [&](uint64_t /*ino*/, std::string_view name) { visit(name); });
}

}  // namespace dcfs

#endif  // BEDROCK_DIRENTS_H_
