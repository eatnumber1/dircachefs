// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Negotiation and ring setup. The requests and their timing are in
// vhost_user_blk_requests.cc.
#include "test/qemu/vhost_user_blk.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "test/qemu/request_schedule.h"
#include "test/qemu/time_travel_controller.h"
#include "test/qemu/vhost_user_blk_wire.h"

namespace dcfs {

VhostUserLink::~VhostUserLink() = default;

GuestMemory::~GuestMemory() = default;

BlockStore::~BlockStore() = default;
namespace {

constexpr std::uint64_t Bit(int n) { return std::uint64_t{1} << n; }
// Transport features: VHOST_USER_F_PROTOCOL_FEATURES (vhost_user.h), then
// virtio's VIRTIO_F_VERSION_1 and VIRTIO_RING_F_INDIRECT_DESC, and
// virtio-blk's VIRTIO_BLK_F_FLUSH, VIRTIO_BLK_F_BLK_SIZE and
// VIRTIO_BLK_F_SEG_MAX (include/uapi/linux/virtio_{config,ring,blk}.h).
constexpr int kFeatureProtocolFeatures = 30;
constexpr int kFeatureVersion1 = 32;
constexpr int kFeatureIndirectDesc = 28;
constexpr int kFeatureBlkFlush = 9;
constexpr int kFeatureBlkSize = 6;
// Without SEG_MAX the guest's virtio_blk allows one segment for a request
// (Linux v6.18 drivers/block/virtio_blk.c, virtblk_read_limits: "if (err ||
// !sg_elems) sg_elems = 1"), so a request is a run of contiguous pages and
// request counts follow the page allocator (README.md, "Disk request
// counts"). seg_max is the queue size less two, as a default QEMU virtio-blk
// offers (QEMU 11.0.3 hw/block/virtio-blk.c, virtio_blk_update_config:
// queue_size - 2 with seg-max-adjust, whose default is on). The queue is the
// guest's: virtio_uml gives it 256 entries (a guest's
// /sys/block/vdb/mq/0/nr_tags reads 256).
constexpr int kFeatureBlkSegMax = 2;
// VIRTIO_BLK_F_SIZE_MAX: one page, so pages never merge into a segment
// because they are physically adjacent, and a request is at most seg_max
// pages: where it ends follows the sequence of pages written, not where the
// allocator put them (Linux v6.18 virtio_blk.c, virtblk_read_limits;
// blk-merge.c, bvec_split_segs, ll_new_hw_segment). The request counts in
// guest/*.expected are those of this device shape (README.md, "Disk request
// counts").
constexpr int kFeatureBlkSizeMax = 1;
constexpr std::uint32_t kSizeMax = 4096;
constexpr std::uint32_t kQueueSize = 256;
constexpr std::uint32_t kSegMax = kQueueSize - 2;
constexpr std::uint64_t kOfferedFeatures =
    Bit(kFeatureProtocolFeatures) | Bit(kFeatureVersion1) |
    Bit(kFeatureIndirectDesc) | Bit(kFeatureBlkFlush) | Bit(kFeatureBlkSize) |
    Bit(kFeatureBlkSegMax) | Bit(kFeatureBlkSizeMax);
// VHOST_USER_PROTOCOL_F_* (vhost_user.h): no MQ, one queue.
constexpr int kProtocolReplyAck = 3;
constexpr int kProtocolSlaveReq = 5;
constexpr int kProtocolConfig = 9;
constexpr int kProtocolInband = 14;
constexpr std::uint64_t kOfferedProtocolFeatures =
    Bit(kProtocolReplyAck) | Bit(kProtocolSlaveReq) | Bit(kProtocolConfig) |
    Bit(kProtocolInband);

// struct vhost_user_mem_regions: num and padding, then regions of struct
// vhost_user_mem_region (guest_addr, size, user_addr, mmap_offset). The
// spec's limit is VHOST_MEMORY_MAX_NREGIONS.
constexpr std::uint32_t kMaxRegions = 8;
constexpr std::size_t kMemTableHeaderBytes = 8;
constexpr std::size_t kRegionBytes = 32;
constexpr std::size_t kRegionGuestAddrOffset = 0;
constexpr std::size_t kRegionSizeOffset = 8;
constexpr std::size_t kRegionUserAddrOffset = 16;
constexpr std::size_t kRegionMmapOffsetOffset = 24;
// struct vhost_user_vring_addr: index, flags, desc, used, avail, log.
constexpr std::size_t kVringAddrBytes = 40;
constexpr std::size_t kVringAddrIndexOffset = 0;
constexpr std::size_t kVringAddrDescOffset = 8;
constexpr std::size_t kVringAddrUsedOffset = 16;
constexpr std::size_t kVringAddrAvailOffset = 24;
// struct vhost_user_config: offset, size, flags, then the buffer.
constexpr std::size_t kConfigHeaderBytes = 12;
constexpr std::size_t kConfigOffsetOffset = 0;
constexpr std::size_t kConfigSizeOffset = 4;
constexpr std::size_t kConfigFlagsOffset = 8;
// virtio_ring.h: a queue size is a power of two, at most 32768.
constexpr std::uint32_t kMaxQueueSize = 32768;
// struct virtio_blk_config up to blk_size: capacity (u64 at 0), size_max,
// seg_max (u32 at 12), geometry, blk_size (u32 at 20).
constexpr std::size_t kBlkConfigBytes = 24;
constexpr std::size_t kBlkConfigSizeMaxOffset = 8;
constexpr std::size_t kBlkConfigSegMaxOffset = 12;
constexpr std::size_t kBlkConfigBlkSizeOffset = 20;

absl::Status WrongSize(std::uint32_t request, std::size_t got,
                       std::size_t want) {
  return absl::InvalidArgumentError(absl::StrCat(
      "request ", request, " has a payload of ", got, " bytes, not ", want));
}

absl::StatusOr<std::uint64_t> IntegerPayload(const VhostUserMessage &message) {
  if (message.payload.size() != kIntegerPayloadBytes) {
    return WrongSize(message.request, message.payload.size(),
                     kIntegerPayloadBytes);
  }
  return LoadLe<std::uint64_t>(message.payload, 0);
}

// The `num` of a struct vhost_user_vring_state: only queue 0 exists.
absl::StatusOr<std::uint32_t> VringStateNum(const VhostUserMessage &message) {
  if (message.payload.size() != kVringStateBytes) {
    return WrongSize(message.request, message.payload.size(), kVringStateBytes);
  }
  if (LoadLe<std::uint32_t>(message.payload, kVringStateIndexOffset) != 0) {
    return absl::InvalidArgumentError("this device has queue 0 only");
  }
  return LoadLe<std::uint32_t>(message.payload, kVringStateNumOffset);
}

}  // namespace

absl::StatusOr<std::unique_ptr<VhostUserBlk>> VhostUserBlk::Create(
    VhostUserLink *link, GuestMemory *memory, BlockStore *store,
    TimeTravelController *controller, VhostUserBlkLatencies latencies,
    RequestSchedule *schedule, std::size_t disk, RequestLogSink *request_log) {
  if (link == nullptr || memory == nullptr || store == nullptr ||
      controller == nullptr) {
    return absl::InvalidArgumentError("null argument");
  }
  return std::unique_ptr<VhostUserBlk>(new VhostUserBlk(
      link, memory, store, controller, latencies, schedule, disk, request_log));
}

VhostUserBlk::VhostUserBlk(VhostUserLink *link, GuestMemory *memory,
                           BlockStore *store, TimeTravelController *controller,
                           VhostUserBlkLatencies latencies,
                           RequestSchedule *schedule, std::size_t disk,
                           RequestLogSink *request_log)
    : link_(link),
      memory_(memory),
      store_(store),
      controller_(controller),
      latencies_(latencies),
      schedule_(schedule),
      disk_(disk),
      request_log_(schedule != nullptr && request_log != nullptr && *request_log
                       ? request_log
                       : nullptr) {}

std::optional<std::span<std::byte>> VhostUserBlk::Lookup(std::uint64_t addr,
                                                         std::uint64_t len,
                                                         bool user) const {
  // A buffer must lie in one region. virtio_uml sends one region whose
  // user_addr equals its guest_addr (vhost_user_init_mem_region).
  for (const Region &region : regions_) {
    std::uint64_t base = user ? region.user_addr : region.guest_addr;
    if (addr >= base && len <= region.bytes.size() &&
        addr - base <= region.bytes.size() - len) {
      return region.bytes.subspan(addr - base, len);
    }
  }
  return std::nullopt;
}

absl::StatusOr<std::span<std::byte>> VhostUserBlk::Translate(std::uint64_t addr,
                                                             std::uint64_t len,
                                                             bool user) const {
  std::optional<std::span<std::byte>> bytes = Lookup(addr, len, user);
  if (bytes.has_value()) return *bytes;
  // A protocol error of the guest, not OutOfRange: that is the end of its
  // time-travel socket, which the host program takes as a clean run.
  return absl::InvalidArgumentError(
      absl::StrCat(len, " bytes at ", addr, " are not in the guest's memory"));
}

absl::Status VhostUserBlk::ReplyWith(const VhostUserMessage &request,
                                     std::vector<std::byte> payload) {
  return link_->Reply({.request = request.request,
                       .flags = kVhostUserVersion | kVhostUserFlagReply,
                       .payload = std::move(payload),
                       .fds = {}});
}

absl::Status VhostUserBlk::Ack(const VhostUserMessage &request,
                               std::uint64_t value) {
  if ((request.flags & kVhostUserFlagNeedReply) == 0) return absl::OkStatus();
  std::vector<std::byte> payload;
  AppendLe<std::uint64_t>(payload, value);
  return ReplyWith(request, std::move(payload));
}

absl::Status VhostUserBlk::HandleMessage(const VhostUserMessage &message) {
  switch (message.request) {
    case kVhostUserGetFeatures: {
      std::vector<std::byte> out;
      AppendLe<std::uint64_t>(out, kOfferedFeatures);
      return ReplyWith(message, std::move(out));
    }
    case kVhostUserSetFeatures:
      return SetFeatures(message);
    case kVhostUserGetProtocolFeatures: {
      std::vector<std::byte> out;
      AppendLe<std::uint64_t>(out, kOfferedProtocolFeatures);
      return ReplyWith(message, std::move(out));
    }
    case kVhostUserSetProtocolFeatures:
      return SetProtocolFeatures(message);
    case kVhostUserSetOwner:
      return Ack(message, 0);
    case kVhostUserSetSlaveReqFd:
      if (message.fds.size() != 1) {
        return absl::InvalidArgumentError("SET_SLAVE_REQ_FD needs one fd");
      }
      backend_request_channel_ = true;
      return Ack(message, 0);
    case kVhostUserSetMemTable:
      return SetMemTable(message);
    case kVhostUserSetVringNum:
      return SetVringNum(message);
    case kVhostUserSetVringBase:
      return SetVringBase(message);
    case kVhostUserGetVringBase:
      return GetVringBase(message);
    case kVhostUserSetVringAddr:
      return SetVringAddr(message);
    case kVhostUserSetVringEnable:
      return SetVringEnable(message);
    case kVhostUserGetConfig:
      return GetConfig(message);
    case kVhostUserVringKick: {
      RETURN_IF_ERROR(VringStateNum(message).status());
      RETURN_IF_ERROR(Kick());
      // The guest is blocked on this reply (REPLY_ACK): it goes only once
      // every request is on the controller's calendar. After a cut it is
      // answered too, so that the guest goes on to its time-travel link,
      // which is closed, and panics there (SetPowerCut).
      return Ack(message, 0);
    }
    default:
      return absl::UnimplementedError(
          absl::StrCat("vhost-user request ", message.request));
  }
}

absl::Status VhostUserBlk::SetFeatures(const VhostUserMessage &message) {
  ASSIGN_OR_RETURN(std::uint64_t features, IntegerPayload(message));
  if ((features & ~kOfferedFeatures) != 0) {
    return absl::InvalidArgumentError(absl::StrCat(
        "features ", features & ~kOfferedFeatures, " were not offered"));
  }
  return Ack(message, 0);
}

absl::Status VhostUserBlk::SetProtocolFeatures(
    const VhostUserMessage &message) {
  ASSIGN_OR_RETURN(std::uint64_t features, IntegerPayload(message));
  if ((features & ~kOfferedProtocolFeatures) != 0) {
    return absl::InvalidArgumentError(
        absl::StrCat("protocol features ", features & ~kOfferedProtocolFeatures,
                     " were not offered"));
  }
  // Without them virtio_uml uses a plain call fd, and a completion reaches
  // the guest with no time (virtio_uml.c: vu_setup_vq_call_fd).
  if ((features & Bit(kProtocolInband)) == 0) {
    return absl::FailedPreconditionError(
        "the guest did not accept INBAND_NOTIFICATIONS, without which "
        "completions are not timestamped");
  }
  if ((features & Bit(kProtocolSlaveReq)) == 0) {
    return absl::FailedPreconditionError(
        "the guest did not accept SLAVE_REQ, the channel INBAND "
        "notifications travel on");
  }
  // The kick's reply is what blocks the guest until its requests are queued
  // (vhost_user_send, virtio_uml.c).
  if ((features & Bit(kProtocolReplyAck)) == 0) {
    return absl::FailedPreconditionError(
        "the guest did not accept REPLY_ACK, without which a kick does not "
        "wait for its requests to be queued");
  }
  return Ack(message, 0);
}

absl::Status VhostUserBlk::SetMemTable(const VhostUserMessage &message) {
  const std::vector<std::byte> &payload = message.payload;
  if (payload.size() < kMemTableHeaderBytes) {
    return WrongSize(message.request, payload.size(), kMemTableHeaderBytes);
  }
  std::uint32_t count = LoadLe<std::uint32_t>(payload, 0);
  if (count > kMaxRegions) {
    return absl::InvalidArgumentError(absl::StrCat(count, " regions"));
  }
  std::size_t want = kMemTableHeaderBytes + (count * kRegionBytes);
  if (payload.size() != want) {
    return WrongSize(message.request, payload.size(), want);
  }
  if (message.fds.size() != count) {
    return absl::InvalidArgumentError(
        absl::StrCat(count, " regions came with ", message.fds.size(), " fds"));
  }
  std::vector<Region> regions;
  regions.reserve(count);
  for (std::uint32_t i = 0; i < count; ++i) {
    std::size_t at = kMemTableHeaderBytes + (i * kRegionBytes);
    ASSIGN_OR_RETURN(
        std::span<std::byte> bytes,
        memory_->Map(
            message.fds[i],
            LoadLe<std::uint64_t>(payload, at + kRegionMmapOffsetOffset),
            LoadLe<std::uint64_t>(payload, at + kRegionSizeOffset)));
    regions.push_back({.guest_addr = LoadLe<std::uint64_t>(
                           payload, at + kRegionGuestAddrOffset),
                       .user_addr = LoadLe<std::uint64_t>(
                           payload, at + kRegionUserAddrOffset),
                       .bytes = bytes});
  }
  regions_ = std::move(regions);
  return Ack(message, 0);
}

absl::Status VhostUserBlk::SetVringNum(const VhostUserMessage &message) {
  ASSIGN_OR_RETURN(std::uint32_t num, VringStateNum(message));
  if (num == 0 || num > kMaxQueueSize || !std::has_single_bit(num)) {
    return absl::InvalidArgumentError(
        absl::StrCat("queue size ", num, " is not a power of two"));
  }
  queue_size_ = num;
  return Ack(message, 0);
}

absl::Status VhostUserBlk::SetVringBase(const VhostUserMessage &message) {
  ASSIGN_OR_RETURN(std::uint32_t base, VringStateNum(message));
  last_avail_ = used_idx_ = static_cast<std::uint16_t>(base);
  return Ack(message, 0);
}

absl::Status VhostUserBlk::GetVringBase(const VhostUserMessage &message) {
  RETURN_IF_ERROR(VringStateNum(message).status());
  // The guest stops the ring and takes where the device stopped.
  vring_enabled_ = false;
  std::vector<std::byte> out;
  AppendLe<std::uint32_t>(out, 0);
  AppendLe<std::uint32_t>(out, last_avail_);
  return ReplyWith(message, std::move(out));
}

absl::Status VhostUserBlk::SetVringEnable(const VhostUserMessage &message) {
  ASSIGN_OR_RETURN(std::uint32_t enable, VringStateNum(message));
  vring_enabled_ = enable != 0;
  return Ack(message, 0);
}

absl::Status VhostUserBlk::SetVringAddr(const VhostUserMessage &message) {
  const std::vector<std::byte> &payload = message.payload;
  if (payload.size() != kVringAddrBytes) {
    return WrongSize(message.request, payload.size(), kVringAddrBytes);
  }
  if (LoadLe<std::uint32_t>(payload, kVringAddrIndexOffset) != 0) {
    return absl::InvalidArgumentError("this device has queue 0 only");
  }
  if (queue_size_ == 0) {
    return absl::FailedPreconditionError("SET_VRING_ADDR before SET_VRING_NUM");
  }
  std::uint64_t desc = LoadLe<std::uint64_t>(payload, kVringAddrDescOffset);
  std::uint64_t used = LoadLe<std::uint64_t>(payload, kVringAddrUsedOffset);
  std::uint64_t avail = LoadLe<std::uint64_t>(payload, kVringAddrAvailOffset);
  // The three areas of the split ring (virtio 1.x 2.7) must be in memory.
  RETURN_IF_ERROR(
      Translate(desc, kDescriptorBytes * queue_size_, true).status());
  RETURN_IF_ERROR(Translate(avail, AvailAreaBytes(queue_size_), true).status());
  RETURN_IF_ERROR(Translate(used, UsedAreaBytes(queue_size_), true).status());
  desc_addr_ = desc;
  avail_addr_ = avail;
  used_addr_ = used;
  vring_addressed_ = true;
  return Ack(message, 0);
}

absl::Status VhostUserBlk::GetConfig(const VhostUserMessage &message) {
  const std::vector<std::byte> &payload = message.payload;
  if (payload.size() < kConfigHeaderBytes) {
    return WrongSize(message.request, payload.size(), kConfigHeaderBytes);
  }
  std::uint32_t offset = LoadLe<std::uint32_t>(payload, kConfigOffsetOffset);
  std::uint32_t size = LoadLe<std::uint32_t>(payload, kConfigSizeOffset);
  // The guest sends the buffer the reply fills, `size` bytes.
  if (payload.size() != kConfigHeaderBytes + size) {
    return WrongSize(message.request, payload.size(),
                     kConfigHeaderBytes + size);
  }
  std::vector<std::byte> config(kBlkConfigBytes);
  StoreLe<std::uint64_t>(config, 0, store_->size_bytes() / kBlkSectorBytes);
  StoreLe<std::uint32_t>(config, kBlkConfigSizeMaxOffset, kSizeMax);
  StoreLe<std::uint32_t>(config, kBlkConfigSegMaxOffset, kSegMax);
  StoreLe<std::uint32_t>(config, kBlkConfigBlkSizeOffset,
                         static_cast<std::uint32_t>(kBlkSectorBytes));
  std::size_t from = std::min<std::size_t>(offset, config.size());
  std::size_t count = std::min<std::size_t>(size, config.size() - from);
  std::vector<std::byte> out;
  AppendLe<std::uint32_t>(out, offset);
  AppendLe<std::uint32_t>(out, static_cast<std::uint32_t>(count));
  AppendLe<std::uint32_t>(out,
                          LoadLe<std::uint32_t>(payload, kConfigFlagsOffset));
  std::span<const std::byte> piece = std::span(config).subspan(from, count);
  out.insert(out.end(), piece.begin(), piece.end());
  return ReplyWith(message, std::move(out));
}

}  // namespace dcfs
