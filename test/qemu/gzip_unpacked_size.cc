// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/gzip_unpacked_size.h"

#include <zconf.h>
#include <zlib.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"

namespace dcfs::guest_margin {
namespace {

constexpr size_t kSinkBytes = 65536;

// The offset of the first byte of `bytes` from `from` that is not zero.
size_t SkipZeros(std::string_view bytes, size_t from) {
  while (from < bytes.size() && bytes[from] == '\0') ++from;
  return from;
}

}  // namespace

absl::StatusOr<std::string> Gunzip(std::string_view archive) {
  z_stream stream = {};
  // 16 + the largest window: a gzip header, which ends the member at its
  // trailer.
  if (inflateInit2(&stream, 16 + MAX_WBITS) != Z_OK) {
    return absl::InternalError("zlib: inflateInit2 failed");
  }
  std::string unpacked;
  uint64_t members = 0;
  std::array<Bytef, kSinkBytes> sink = {};
  size_t offset = SkipZeros(archive, 0);
  absl::Status status = absl::OkStatus();
  while (offset < archive.size() && status.ok()) {
    stream.next_in =
        reinterpret_cast<Bytef *>(const_cast<char *>(archive.data() + offset));
    stream.avail_in = static_cast<uInt>(archive.size() - offset);
    int result = Z_OK;
    while (result == Z_OK) {
      stream.next_out = sink.data();
      stream.avail_out = static_cast<uInt>(sink.size());
      result = inflate(&stream, Z_NO_FLUSH);
      unpacked.append(reinterpret_cast<char *>(sink.data()),
                      sink.size() - stream.avail_out);
    }
    if (result != Z_STREAM_END) {
      status = absl::InvalidArgumentError(
          absl::StrCat("gzip member ", members, " at byte ", offset, ": ",
                       stream.msg != nullptr ? stream.msg : "ends early"));
      break;
    }
    ++members;
    offset = SkipZeros(archive,
                       archive.size() - static_cast<size_t>(stream.avail_in));
    inflateReset(&stream);
  }
  inflateEnd(&stream);
  if (!status.ok()) return status;
  if (members == 0) return absl::InvalidArgumentError("no gzip member");
  return unpacked;
}

}  // namespace dcfs::guest_margin
