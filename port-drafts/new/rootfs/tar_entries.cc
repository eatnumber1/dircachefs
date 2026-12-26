// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "third_party/debian/tar_entries.h"

#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/status.h"

namespace dcfs {
namespace {

// A tar is blocks: a header, then the contents padded to a block; two blocks of
// zeros end it.
constexpr size_t kBlock = 512;

// A field of the header (POSIX.1-2017, pax, "ustar Interchange Format").
struct Field {
  size_t offset;
  size_t size;
};
constexpr Field kName = {.offset = 0, .size = 100};
constexpr Field kMode = {.offset = 100, .size = 8};
constexpr Field kUid = {.offset = 108, .size = 8};
constexpr Field kGid = {.offset = 116, .size = 8};
constexpr Field kSize = {.offset = 124, .size = 12};
constexpr Field kMtime = {.offset = 136, .size = 12};
constexpr Field kChecksum = {.offset = 148, .size = 8};
constexpr Field kType = {.offset = 156, .size = 1};
constexpr Field kTarget = {.offset = 157, .size = 100};
constexpr Field kMagic = {.offset = 257, .size = 5};
constexpr Field kPrefix = {.offset = 345, .size = 155};
constexpr std::string_view kUstar = "ustar";

std::string_view Bytes(std::string_view header, Field field) {
  return header.substr(field.offset, field.size);
}

// The text of `field`, which a NUL ends unless it is full.
std::string_view Text(std::string_view header, Field field) {
  std::string_view bytes = Bytes(header, field);
  return bytes.substr(0, bytes.find('\0'));
}

// The octal number of `field`, which a NUL or a space ends.
absl::StatusOr<uint64_t> Number(std::string_view header, Field field) {
  std::string_view digits = Bytes(header, field);
  digits = digits.substr(0, digits.find_first_of(std::string_view("\0 ", 2)));
  uint64_t number = 0;
  for (char digit : digits) {
    if (digit < '0' || digit > '7') {
      return InvalidArgumentErrorBuilder()
             << "a tar header holds a number that is not octal: "
             << Text(header, kName);
    }
    constexpr uint64_t kOctal = 8;
    number = (number * kOctal) + static_cast<uint64_t>(digit - '0');
  }
  return number;
}

// The sum of the header's bytes, those of the checksum as spaces.
uint64_t Checksum(std::string_view header) {
  uint64_t sum = kChecksum.size * uint64_t{' '};
  for (size_t i = 0; i < header.size(); ++i) {
    if (i >= kChecksum.offset && i < kChecksum.offset + kChecksum.size) continue;
    sum += static_cast<unsigned char>(header[i]);
  }
  return sum;
}

size_t Padding(size_t size) { return (kBlock - (size % kBlock)) % kBlock; }

absl::StatusOr<TarKind> KindOf(std::string_view header) {
  char type = header[kType.offset];
  switch (type) {
    case '0':
      return TarKind::kFile;
    case '1':
      return TarKind::kHardLink;
    case '2':
      return TarKind::kSymlink;
    case '5':
      return TarKind::kDirectory;
    default:
      return InvalidArgumentErrorBuilder()
             << Text(header, kName) << ": unsupported type of tar entry, '"
             << std::string_view(&type, 1) << "'";
  }
}

char TypeOf(TarKind kind) {
  switch (kind) {
    case TarKind::kFile:
      return '0';
    case TarKind::kHardLink:
      return '1';
    case TarKind::kSymlink:
      return '2';
    case TarKind::kDirectory:
      return '5';
  }
}

absl::StatusOr<TarEntry> ReadHeader(std::string_view header) {
  ASSIGN_OR_RETURN(uint64_t checksum, Number(header, kChecksum));
  if (Bytes(header, kMagic) != kUstar || checksum != Checksum(header)) {
    return InvalidArgumentErrorBuilder() << "not a ustar header";
  }
  TarEntry entry;
  std::string_view prefix = Text(header, kPrefix);
  entry.name = absl::StrCat(prefix, prefix.empty() ? "" : "/",
                            Text(header, kName));
  ASSIGN_OR_RETURN(entry.kind, KindOf(header));
  ASSIGN_OR_RETURN(uint64_t mode, Number(header, kMode));
  ASSIGN_OR_RETURN(uint64_t uid, Number(header, kUid));
  ASSIGN_OR_RETURN(uint64_t gid, Number(header, kGid));
  ASSIGN_OR_RETURN(uint64_t mtime, Number(header, kMtime));
  // Eight and twelve octal digits fit these types.
  constexpr mode_t kPermissions = 07777;
  entry.mode = static_cast<mode_t>(mode) & kPermissions;
  entry.uid = static_cast<uid_t>(uid);
  entry.gid = static_cast<gid_t>(gid);
  entry.mtime = static_cast<int64_t>(mtime);
  entry.target = Text(header, kTarget);
  return entry;
}

// Puts `text` in `field` of `header`.
absl::Status Put(std::string &header, Field field, std::string_view text) {
  if (text.size() > field.size) {
    return InvalidArgumentErrorBuilder()
           << "too long for a ustar header: " << text;
  }
  header.replace(field.offset, text.size(), text);
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<std::vector<TarEntry>> ReadTar(std::string_view tar) {
  std::vector<TarEntry> entries;
  for (;;) {
    if (tar.size() < kBlock) {
      return InvalidArgumentErrorBuilder() << "a tar with no end";
    }
    std::string_view header = tar.substr(0, kBlock);
    if (absl::c_all_of(header, [](char c) { return c == '\0'; })) {
      return entries;
    }
    tar.remove_prefix(kBlock);
    ASSIGN_OR_RETURN(TarEntry entry, ReadHeader(header));
    if (entry.kind == TarKind::kFile) {
      ASSIGN_OR_RETURN(uint64_t size, Number(header, kSize));
      if (size > tar.size() || Padding(size) > tar.size() - size) {
        return InvalidArgumentErrorBuilder()
               << entry.name << ": the tar ends inside this file";
      }
      entry.contents = tar.substr(0, size);
      tar.remove_prefix(size + Padding(size));
    }
    entries.push_back(std::move(entry));
  }
}

absl::StatusOr<std::string> WriteTar(std::span<const TarEntry> entries) {
  std::string tar;
  for (const TarEntry &entry : entries) {
    std::string header(kBlock, '\0');
    RETURN_IF_ERROR(Put(header, kName, entry.name));
    RETURN_IF_ERROR(Put(header, kMode, absl::StrFormat("%07o", entry.mode)));
    RETURN_IF_ERROR(Put(header, kUid, absl::StrFormat("%07o", entry.uid)));
    RETURN_IF_ERROR(Put(header, kGid, absl::StrFormat("%07o", entry.gid)));
    RETURN_IF_ERROR(
        Put(header, kSize, absl::StrFormat("%011o", entry.contents.size())));
    RETURN_IF_ERROR(Put(header, kMtime, absl::StrFormat("%011o", entry.mtime)));
    header[kType.offset] = TypeOf(entry.kind);
    RETURN_IF_ERROR(Put(header, kTarget, entry.target));
    // The magic, its NUL and the version.
    RETURN_IF_ERROR(Put(header, {.offset = kMagic.offset, .size = 8},
                        std::string_view("ustar\00000", 8)));
    RETURN_IF_ERROR(
        Put(header, kChecksum, absl::StrFormat("%06o", Checksum(header))));
    absl::StrAppend(&tar, header, entry.contents,
                    std::string(Padding(entry.contents.size()), '\0'));
  }
  tar.append(2 * kBlock, '\0');
  return tar;
}

}  // namespace dcfs
