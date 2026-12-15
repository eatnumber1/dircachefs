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
// The header's fields, by index (0 is c_ino): the mode, the size of the file
// and the size of its name.
constexpr int kModeField = 1;
constexpr int kFileSizeField = 6;
constexpr int kNameSizeField = 11;
constexpr size_t kMagicDigits = 6;
constexpr size_t kFieldDigits = 8;
// The cpio entries' name and data are aligned to four bytes.
constexpr size_t kAlignment = 4;

// Header field `index` (0 is c_ino): eight hexadecimal digits after the
// six of the magic number.
bool Field(std::string_view header, int index, uint64_t *value) {
  return absl::SimpleHexAtoi(
      header.substr(kMagicDigits + (kFieldDigits * index), kFieldDigits),
      value);
}

size_t Align4(size_t offset) {
  return (offset + kAlignment - 1) & ~(kAlignment - 1);
}

// The mode, size and name size of the entry whose header is `header`, or
// false when it is not a header.
struct Entry {
  uint64_t mode = 0;
  uint64_t size = 0;
  uint64_t name_size = 0;
};

bool ParseHeader(std::string_view header, Entry *entry) {
  return header.size() >= kHeaderBytes &&
         (header.starts_with("070701") || header.starts_with("070702")) &&
         Field(header, kModeField, &entry->mode) &&
         Field(header, kFileSizeField, &entry->size) &&
         Field(header, kNameSizeField, &entry->name_size);
}

// The pages an entry of `mode` with data `body` takes of the tmpfs.
uint64_t PagesOf(uint64_t mode, std::string_view body) {
  if ((mode & kFileTypeMask) == kRegularFile) {
    return (body.size() + kPageBytes - 1) / kPageBytes;
  }
  if ((mode & kFileTypeMask) == kSymlink) {
    // do_symlink hands the kernel the body up to its first NUL, and
    // shmem_symlink keeps a target inline only if it and its NUL fit in
    // SHORT_SYMLINK_LEN bytes.
    size_t length = std::min(body.size(), body.find('\0'));
    return length + 1 > kShortSymlinkLen ? 1 : 0;
  }
  return 0;
}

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
    Entry entry;
    if (!ParseHeader(cpio.substr(offset, kHeaderBytes), &entry)) {
      return absl::InvalidArgumentError(
          absl::StrCat("no cpio header at byte ", offset));
    }
    size_t name_at = offset + kHeaderBytes;
    size_t data_at = Align4(name_at + entry.name_size);
    if (entry.name_size == 0 || data_at + entry.size > cpio.size()) {
      return absl::InvalidArgumentError(
          absl::StrCat("the cpio entry at byte ", offset, " ends early"));
    }
    pages += PagesOf(entry.mode, cpio.substr(data_at, entry.size));
    offset = Align4(data_at + entry.size);
  }
  return pages;
}

}  // namespace dcfs::guest_margin
