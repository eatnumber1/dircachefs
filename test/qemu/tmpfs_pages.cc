// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/tmpfs_pages.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"

namespace dcfs::guest_margin {
namespace {

constexpr size_t kHeaderBytes = 110;
constexpr size_t kShortSymlinkLen = 128;
constexpr uint64_t kFileTypeMask = 0170000;
constexpr uint64_t kRegularFile = 0100000;
constexpr uint64_t kSymlink = 0120000;

// Header field `index` (0 is c_ino): eight hexadecimal digits after the
// six of the magic number.
bool Field(std::string_view header, int index, uint64_t *value) {
  return absl::SimpleHexAtoi(header.substr(6 + 8 * index, 8), value);
}

size_t Align4(size_t offset) { return (offset + 3) & ~size_t{3}; }

}  // namespace

absl::StatusOr<uint64_t> TmpfsPages(std::string_view cpio) {
  uint64_t pages = 0;
  size_t offset = 0;
  while (offset < cpio.size()) {
    // Zeros between archives and after the last.
    if (cpio[offset] == '\0') {
      ++offset;
      continue;
    }
    const std::string_view header = cpio.substr(offset, kHeaderBytes);
    uint64_t mode = 0, size = 0, name_size = 0;
    if (header.size() < kHeaderBytes ||
        (header.substr(0, 6) != "070701" && header.substr(0, 6) != "070702") ||
        !Field(header, 1, &mode) || !Field(header, 6, &size) ||
        !Field(header, 11, &name_size)) {
      return absl::InvalidArgumentError(
          absl::StrCat("no cpio header at byte ", offset));
    }
    const size_t name_at = offset + kHeaderBytes;
    const size_t data_at = Align4(name_at + name_size);
    if (name_size == 0 || data_at + size > cpio.size()) {
      return absl::InvalidArgumentError(
          absl::StrCat("the cpio entry at byte ", offset, " ends early"));
    }
    if ((mode & kFileTypeMask) == kRegularFile) {
      pages += (size + kPageBytes - 1) / kPageBytes;
    } else if ((mode & kFileTypeMask) == kSymlink) {
      // do_symlink hands the kernel the body up to its first NUL, and
      // shmem_symlink keeps a target inline only if it and its NUL fit in
      // SHORT_SYMLINK_LEN bytes.
      const std::string_view body = cpio.substr(data_at, size);
      const size_t length = std::min(body.size(), body.find('\0'));
      if (length + 1 > kShortSymlinkLen) ++pages;
    }
    offset = Align4(data_at + size);
  }
  return pages;
}

}  // namespace dcfs::guest_margin
