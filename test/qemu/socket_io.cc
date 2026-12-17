// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/socket_io.h"

#include <cstddef>
#include <span>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"

namespace dcfs {
namespace {

absl::Status Read(const FileDescriptor &socket, std::span<std::byte> buffer,
                  bool begun) {
  size_t have = 0;
  while (have < buffer.size()) {
    absl::StatusOr<size_t> count = backing::BackingRead(
        socket, buffer.data() + have, buffer.size() - have);
    if (!count.ok()) return count.status();
    if (*count == 0) {
      if (have == 0 && !begun) return absl::OutOfRangeError("peer closed");
      return absl::DataLossError(absl::StrCat("peer closed after ", have,
                                              " of ", buffer.size(), " bytes"));
    }
    have += *count;
  }
  return absl::OkStatus();
}

}  // namespace

absl::Status ReadMessage(const FileDescriptor &socket,
                         std::span<std::byte> buffer) {
  return Read(socket, buffer, false);
}

absl::Status ReadRest(const FileDescriptor &socket,
                      std::span<std::byte> buffer) {
  return Read(socket, buffer, true);
}

absl::Status WriteAll(const FileDescriptor &socket,
                      std::span<const std::byte> data) {
  while (!data.empty()) {
    absl::StatusOr<size_t> count =
        syscalls::send(socket, data.data(), data.size(), MSG_NOSIGNAL);
    if (!count.ok()) return count.status();
    data = data.subspan(*count);
  }
  return absl::OkStatus();
}

}  // namespace dcfs
