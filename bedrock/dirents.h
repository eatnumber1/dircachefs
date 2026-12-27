// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The walk over what getdents64(2) wrote into a buffer: records of
// linux_dirent64 (bedrock/syscalls.h), each d_reclen bytes, the name NUL
// terminated at the end of the fixed head. One walk, so that no caller steps
// a pointer through the buffer or casts it to the record: the head is copied
// out (bedrock/span_of.h).
#ifndef BEDROCK_DIRENTS_H_
#define BEDROCK_DIRENTS_H_

#include <dirent.h>
#include <sys/types.h>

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

namespace bedrock {

// A record of linux_dirent64.
struct Dirent {
  uint64_t ino = 0;
  int64_t next = 0;  // d_off: where the listing goes on after it
  uint8_t type = 0;  // d_type
  std::string_view name;
};

// The S_IFMT bits of d_type `type`; 0 if the filesystem does not say.
constexpr mode_t ModeOfDirentType(uint8_t type) {
  return static_cast<mode_t>(DTTOIF(type));
}

// Calls `visit(dirent)` for each record of `records` (the bytes getdents64
// returned), "." and ".." too. EIO, dcfs's own (as fuse_wire.cc's for a
// malformed FUSE message), at bytes no kernel writes: too few for a record's
// head, a length that is shorter than the head or past the end, a name with no
// NUL. The names visited before them are then no whole listing, which the
// caller must not take for one.
template <typename Visit>
absl::Status ForEveryDirent(std::span<const char> records, Visit visit) {
  constexpr size_t kInoAt = offsetof(syscalls::linux_dirent64, d_ino);
  constexpr size_t kReclenAt = offsetof(syscalls::linux_dirent64, d_reclen);
  constexpr size_t kOffAt = offsetof(syscalls::linux_dirent64, d_off);
  constexpr size_t kTypeAt = offsetof(syscalls::linux_dirent64, d_type);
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
    visit(Dirent{.ino = Load<uint64_t>(records.subspan(kInoAt)),
                 .next = Load<int64_t>(records.subspan(kOffAt)),
                 .type = Load<uint8_t>(records.subspan(kTypeAt)),
                 .name = field.substr(0, length)});
    records = records.subspan(reclen);
  }
  return absl::OkStatus();
}

// As ForEveryDirent, but `visit(ino, name)`, and not for "." and "..".
template <typename Visit>
absl::Status ForEachDirent(std::span<const char> records, Visit visit) {
  return ForEveryDirent(records, [&](const Dirent &dirent) {
    if (dirent.name != "." && dirent.name != "..") {
      visit(dirent.ino, dirent.name);
    }
  });
}

// As ForEachDirent, for the names alone: `visit(name)`.
template <typename Visit>
absl::Status ForEachDirentName(std::span<const char> records, Visit visit) {
  return ForEachDirent(
      records, [&](uint64_t /*ino*/, std::string_view name) { visit(name); });
}

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_DIRENTS_H_
