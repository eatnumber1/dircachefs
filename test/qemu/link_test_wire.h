// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the tests of the real links share (row F1540, step 7a): building the
// bytes a guest sends on the sockets.
#ifndef TEST_QEMU_LINK_TEST_WIRE_H_
#define TEST_QEMU_LINK_TEST_WIRE_H_

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"

namespace dcfs {

using Bytes = std::vector<std::byte>;

inline Bytes ToBytes(std::string_view text) {
  std::span<const std::byte> view = std::as_bytes(std::span(text));
  return {view.begin(), view.end()};
}

template <typename T>
Bytes AsBytes(const T &value) {
  auto raw = std::bit_cast<std::array<std::byte, sizeof(T)>>(value);
  return Bytes(raw.begin(), raw.end());
}

inline Bytes Concat(Bytes first, const Bytes &second) {
  first.insert(first.end(), second.begin(), second.end());
  return first;
}

// struct vhost_user_header followed by the payload, as virtio_uml sends it.
inline Bytes VhostMessage(std::uint32_t request, std::uint32_t flags,
                          const Bytes &payload) {
  Bytes bytes = AsBytes(request);
  bytes = Concat(std::move(bytes), AsBytes(flags));
  bytes = Concat(std::move(bytes),
                 AsBytes(static_cast<std::uint32_t>(payload.size())));
  return Concat(std::move(bytes), payload);
}

// Up to `count` bytes of the file from its start.
inline absl::StatusOr<Bytes> ReadFileBytes(const FileDescriptor &fd,
                                           std::size_t count) {
  Bytes bytes(count);
  absl::StatusOr<std::size_t> got = BackingPread(fd, bytes.data(), count, 0);
  if (!got.ok()) return got.status();
  bytes.resize(*got);
  return bytes;
}

}  // namespace dcfs

#endif  // TEST_QEMU_LINK_TEST_WIRE_H_
