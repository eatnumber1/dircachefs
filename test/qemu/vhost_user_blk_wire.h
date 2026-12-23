// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The wire layouts VhostUserBlk's two files share: the vhost-user header
// flags and requests (arch/um/drivers/vhost_user.h, Linux v6.18.0), the
// little-endian field access, and payload builders. Little-endian is the
// host's here, and virtqueue fields are little-endian for a version 1 device
// (virtio 1.x 2.4).
#ifndef TEST_QEMU_VHOST_USER_BLK_WIRE_H_
#define TEST_QEMU_VHOST_USER_BLK_WIRE_H_

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace dcfs {

static_assert(std::endian::native == std::endian::little,
              "virtqueues and vhost-user payloads are little-endian here");

// VHOST_USER_VERSION and the flag bits (vhost_user.h).
inline constexpr std::uint32_t kVhostUserVersion = 1;
inline constexpr std::uint32_t kVhostUserFlagReply = 4;
inline constexpr std::uint32_t kVhostUserFlagNeedReply = 8;

// enum vhost_user_request, the ones virtio_uml sends to a block device.
inline constexpr std::uint32_t kVhostUserGetFeatures = 1;
inline constexpr std::uint32_t kVhostUserSetFeatures = 2;
inline constexpr std::uint32_t kVhostUserSetOwner = 3;
inline constexpr std::uint32_t kVhostUserSetMemTable = 5;
inline constexpr std::uint32_t kVhostUserSetVringNum = 8;
inline constexpr std::uint32_t kVhostUserSetVringAddr = 9;
inline constexpr std::uint32_t kVhostUserSetVringBase = 10;
inline constexpr std::uint32_t kVhostUserGetVringBase = 11;
inline constexpr std::uint32_t kVhostUserGetProtocolFeatures = 15;
inline constexpr std::uint32_t kVhostUserSetProtocolFeatures = 16;
inline constexpr std::uint32_t kVhostUserSetVringEnable = 18;
inline constexpr std::uint32_t kVhostUserSetSlaveReqFd = 21;
inline constexpr std::uint32_t kVhostUserGetConfig = 24;
inline constexpr std::uint32_t kVhostUserVringKick = 35;
// enum vhost_user_slave_request.
inline constexpr std::uint32_t kVhostUserSlaveVringCall = 4;

// union vhost_user_payload: an integer, and struct vhost_user_vring_state
// (index, num).
inline constexpr std::size_t kIntegerPayloadBytes = 8;
inline constexpr std::size_t kVringStateBytes = 8;
inline constexpr std::size_t kVringStateIndexOffset = 0;
inline constexpr std::size_t kVringStateNumOffset = 4;

// virtio 1.x 2.7 split virtqueue (include/uapi/linux/virtio_ring.h): a
// descriptor is 16 bytes; avail and used start with flags and idx (2 bytes
// each), then 2-byte and 8-byte ring entries, then one event field of 2
// bytes.
inline constexpr std::uint64_t kDescriptorBytes = 16;
inline constexpr std::uint64_t kRingHeaderBytes = 4;
inline constexpr std::size_t kRingIdxOffset = 2;
inline constexpr std::uint64_t kAvailEntryBytes = 2;
inline constexpr std::uint64_t kUsedEntryBytes = 8;
inline constexpr std::uint64_t kRingEventBytes = 2;
inline constexpr std::uint64_t kBlkSectorBytes = 512;

constexpr std::uint64_t AvailAreaBytes(std::uint64_t queue_size) {
  return kRingHeaderBytes + (kAvailEntryBytes * queue_size) + kRingEventBytes;
}
constexpr std::uint64_t UsedAreaBytes(std::uint64_t queue_size) {
  return kRingHeaderBytes + (kUsedEntryBytes * queue_size) + kRingEventBytes;
}

template <typename T>
T LoadLe(std::span<const std::byte> bytes, std::size_t offset) {
  std::array<std::byte, sizeof(T)> raw = {};
  std::ranges::copy(bytes.subspan(offset, sizeof(T)), raw.begin());
  return std::bit_cast<T>(raw);
}

template <typename T>
void StoreLe(std::span<std::byte> bytes, std::size_t offset, T value) {
  std::ranges::copy(std::bit_cast<std::array<std::byte, sizeof(T)>>(value),
                    bytes.subspan(offset, sizeof(T)).begin());
}

template <typename T>
void AppendLe(std::vector<std::byte> &out, T value) {
  out.resize(out.size() + sizeof value);
  StoreLe<T>(out, out.size() - sizeof value, value);
}

}  // namespace dcfs

#endif  // TEST_QEMU_VHOST_USER_BLK_WIRE_H_
