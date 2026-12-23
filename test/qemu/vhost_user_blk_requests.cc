// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Requests and their timing: the kick, the descriptor chains, the I/O at the
// completion, the used ring and the call. Negotiation and ring setup are in
// vhost_user_blk.cc.
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_cat.h"
#include "test/qemu/request_selector.h"
#include "test/qemu/time_travel_controller.h"
#include "test/qemu/vhost_user_blk.h"
#include "test/qemu/vhost_user_blk_wire.h"

namespace dcfs {
namespace {

// struct vring_desc: addr, len, flags, next; flags VRING_DESC_F_*
// (include/uapi/linux/virtio_ring.h).
constexpr std::size_t kDescAddrOffset = 0;
constexpr std::size_t kDescLenOffset = 8;
constexpr std::size_t kDescFlagsOffset = 12;
constexpr std::size_t kDescNextOffset = 14;
constexpr std::uint16_t kDescNext = 1;
constexpr std::uint16_t kDescWrite = 2;
constexpr std::uint16_t kDescIndirect = 4;
// struct vring_avail and vring_used: the ring starts after flags and idx; a
// used entry is struct vring_used_elem, id and len.
constexpr std::size_t kUsedLenOffset = 4;

// struct virtio_blk_outhdr: type (u32 at 0), ioprio, sector (u64 at 8);
// request types VIRTIO_BLK_T_*, statuses VIRTIO_BLK_S_*
// (include/uapi/linux/virtio_blk.h).
constexpr std::size_t kBlkHeaderBytes = 16;
constexpr std::size_t kBlkHeaderSectorOffset = 8;
constexpr std::uint32_t kBlkIn = 0;
constexpr std::uint32_t kBlkOut = 1;
constexpr std::uint32_t kBlkFlush = 4;
constexpr std::uint32_t kBlkGetId = 8;
constexpr std::uint8_t kStatusOk = 0;
constexpr std::uint8_t kStatusIoErr = 1;
constexpr std::uint8_t kStatusUnsupp = 2;
// VIRTIO_BLK_ID_BYTES, and what GET_ID answers.
constexpr std::size_t kIdBytes = 20;
constexpr char kDeviceId[] = "dcfs-vhost-blk";

}  // namespace

std::optional<VhostUserBlk::Descriptor> VhostUserBlk::ReadDescriptor(
    std::uint64_t table, bool user, std::uint64_t index) const {
  std::optional<std::span<std::byte>> bytes =
      Lookup(table + (kDescriptorBytes * index), kDescriptorBytes, user);
  if (!bytes.has_value()) return std::nullopt;
  return Descriptor{.addr = LoadLe<std::uint64_t>(*bytes, kDescAddrOffset),
                    .len = LoadLe<std::uint32_t>(*bytes, kDescLenOffset),
                    .flags = LoadLe<std::uint16_t>(*bytes, kDescFlagsOffset),
                    .next = LoadLe<std::uint16_t>(*bytes, kDescNextOffset)};
}

// virtio 1.x 2.7.5.3: an indirect descriptor does not chain, and its table is
// a chain of its own that does not nest; 2.7.5.3.1: with the direct
// descriptors before it, no more than the queue size. `budget` is what is
// left of the queue size. The table's length is the guest's word, so the
// budget bounds the loop; each entry is checked against memory as it is read.
bool VhostUserBlk::CollectIndirect(const Descriptor &table,
                                   std::vector<Segment> &chain,
                                   std::uint64_t budget) const {
  std::uint64_t entries = table.len / kDescriptorBytes;
  if ((table.flags & kDescNext) != 0 || entries == 0 || entries > budget ||
      table.len % kDescriptorBytes != 0) {
    return false;
  }
  std::uint64_t at = 0;
  for (std::uint64_t seen = 0; seen < entries; ++seen) {
    std::optional<Descriptor> entry =
        at < entries ? ReadDescriptor(table.addr, false, at) : std::nullopt;
    if (!entry.has_value() || (entry->flags & kDescIndirect) != 0) return false;
    chain.push_back({.addr = entry->addr,
                     .len = entry->len,
                     .device_writes = (entry->flags & kDescWrite) != 0});
    if ((entry->flags & kDescNext) == 0) return true;
    at = entry->next;
  }
  return false;
}

bool VhostUserBlk::CollectChain(std::uint16_t head,
                                std::vector<Segment> &chain) const {
  std::uint64_t index = head;
  // A chain has at most queue_size descriptors; more is a loop.
  for (std::uint64_t seen = 0; seen < queue_size_; ++seen) {
    std::optional<Descriptor> desc =
        index < queue_size_ ? ReadDescriptor(desc_addr_, true, index)
                            : std::nullopt;
    if (!desc.has_value()) return false;
    if ((desc->flags & kDescIndirect) != 0) {
      return CollectIndirect(*desc, chain, queue_size_ - seen);
    }
    chain.push_back({.addr = desc->addr,
                     .len = desc->len,
                     .device_writes = (desc->flags & kDescWrite) != 0});
    if ((desc->flags & kDescNext) == 0) return true;
    index = desc->next;
  }
  return false;
}

VhostUserBlk::Request VhostUserBlk::ParseChain(std::uint16_t head) const {
  Request request{.head = head,
                  .type = 0,
                  .sector = 0,
                  .data = {},
                  .status = std::nullopt,
                  .malformed = true};
  std::vector<Segment> chain;
  // virtio 1.x 5.2.6: header, data, one-byte status.
  if (!CollectChain(head, chain) || chain.size() < 2) return request;
  const Segment &last = chain.back();
  if (!last.device_writes || last.len != 1) return request;
  request.status = last;
  const Segment &header = chain.front();
  if (header.device_writes || header.len < kBlkHeaderBytes) return request;
  std::optional<std::span<std::byte>> bytes =
      Lookup(header.addr, kBlkHeaderBytes, false);
  if (!bytes.has_value()) return request;
  request.type = LoadLe<std::uint32_t>(*bytes, 0);
  request.sector = LoadLe<std::uint64_t>(*bytes, kBlkHeaderSectorOffset);
  request.data.assign(chain.begin() + 1, chain.end() - 1);
  request.malformed = false;
  return request;
}

absl::Status VhostUserBlk::Kick() {
  if (!vring_addressed_ || !vring_enabled_ || !backend_request_channel_) {
    return absl::FailedPreconditionError(
        "kick on a ring that is not set up, enabled and wired for calls");
  }
  ASSIGN_OR_RETURN(std::span<std::byte> avail,
                   Translate(avail_addr_, AvailAreaBytes(queue_size_), true));
  std::atomic_thread_fence(std::memory_order_acquire);
  std::uint16_t idx = LoadLe<std::uint16_t>(avail, kRingIdxOffset);
  if (static_cast<std::uint16_t>(idx - last_avail_) > queue_size_) {
    return absl::InvalidArgumentError(absl::StrCat(
        "avail idx ", idx, " is more than a queue ahead of ", last_avail_));
  }
  // After the cut no request reaches a disk.
  while (last_avail_ != idx && !PoweredOff()) {
    std::uint64_t slot = last_avail_ % queue_size_;
    std::uint16_t head = LoadLe<std::uint16_t>(
        avail, kRingHeaderBytes + (kAvailEntryBytes * slot));
    if (head >= queue_size_) {
      return absl::InvalidArgumentError(
          absl::StrCat("avail head ", head, " is outside the queue"));
    }
    ++last_avail_;
    RETURN_IF_ERROR(Schedule(ParseChain(head)));
  }
  return absl::OkStatus();
}

absl::Status VhostUserBlk::Schedule(Request request) {
  std::uint64_t latency = 0;
  RequestKind kind = RequestKind::kOther;
  if (!request.malformed) {
    switch (request.type) {
      case kBlkIn:
        latency = latencies_.read_ns;
        kind = RequestKind::kRead;
        break;
      case kBlkOut:
        latency = latencies_.write_ns;
        kind = RequestKind::kWrite;
        break;
      case kBlkFlush:
        latency = latencies_.flush_ns;
        kind = RequestKind::kFlush;
        // At the submission: the writes completed before it are the ones
        // it makes stable (BlockStore's comment).
        request.flush_point = store_->FlushPoint();
        break;
      case kBlkGetId:
        latency = latencies_.get_id_ns;
        break;
      default:
        break;  // unsupported: answered at once
    }
  }
  ++requests_in_flight_;
  std::uint64_t due = controller_->now() + latency;
  if (schedule_ == nullptr) return ScheduleCompletion(std::move(request), due);
  request.index = schedule_->Submit(disk_, kind);
  request.kind = kind;
  request.ordinal = schedule_->LastOrdinal(disk_, kind);
  request.submit_ns = controller_->now();
  // The power fails as the request is submitted, so it never reaches the
  // disk (SetPowerCut). In cachefs_wal.tla's terms the crash is a step
  // between two others; nothing of this request has happened.
  if (schedule_->CutsAt(request.index)) {
    Log("TT-CUT", request);
    return power_cut_ == nullptr ? absl::OkStatus() : power_cut_();
  }
  if (kind == RequestKind::kWrite) {
    writes_in_flight_.emplace(request.index, request);
  }
  Track(request, false);
  if (!schedule_->Blocked(request.index)) {
    return ScheduleCompletion(std::move(request), due);
  }
  // A request named after another waits off the calendar until that one
  // completes, then runs at its own due time or at once, whichever is later.
  std::uint64_t index = request.index;
  RETURN_IF_ERROR(schedule_->CheckNoSelfWait(index));
  Track(request, true);
  Log("TT-HELD", request);
  schedule_->Defer(index, [this, request = std::move(request), due] {
    Track(request, false);
    return ScheduleCompletion(request, std::max(due, controller_->now()));
  });
  return absl::OkStatus();
}

void VhostUserBlk::Log(std::string_view event, const Request &request,
                       std::string_view extra) const {
  if (request_log_ == nullptr) return;
  (*request_log_)(event, absl::StrCat(Describe(request), extra));
}

void VhostUserBlk::Track(const Request &request, bool held) {
  if (request_log_ == nullptr) return;
  logged_.insert_or_assign(request.index,
                           LoggedRequest{.request = request, .held = held});
}

std::string VhostUserBlk::Describe(const Request &request) const {
  std::uint64_t bytes = 0;
  for (const Segment &segment : request.data) bytes += segment.len;
  return absl::StrCat("index=", request.index, " disk=", disk_,
                      " kind=", KindName(request.kind), " k=", request.ordinal,
                      " sector=", request.sector, " bytes=", bytes,
                      " submit_ns=", request.submit_ns);
}

absl::Status VhostUserBlk::ScheduleCompletion(Request request,
                                              std::uint64_t time) {
  return controller_->Schedule(
      time, [this, request = std::move(request)] { return Complete(request); });
}

std::optional<std::vector<std::span<std::byte>>> VhostUserBlk::Buffers(
    const Request &request) const {
  bool in = request.type == kBlkIn;
  std::vector<std::span<std::byte>> buffers;
  std::uint64_t total = 0;
  for (const Segment &segment : request.data) {
    std::optional<std::span<std::byte>> bytes =
        Lookup(segment.addr, segment.len, false);
    if (segment.device_writes != in || !bytes.has_value()) return std::nullopt;
    buffers.push_back(*bytes);
    total += segment.len;
  }
  std::uint64_t size = store_->size_bytes();
  if (request.sector > size / kBlkSectorBytes ||
      total > size - (request.sector * kBlkSectorBytes)) {
    return std::nullopt;
  }
  return buffers;
}

absl::Status VhostUserBlk::TakeWritesInFlight() {
  for (const auto &[index, logged] : logged_) {
    Log("TT-INFLIGHT", logged.request,
        absl::StrCat(" held=", logged.held ? 1 : 0));
  }
  for (const auto &[index, request] : writes_in_flight_) {
    std::optional<std::vector<std::span<std::byte>>> buffers = Buffers(request);
    // A write the device cannot read would complete with IOERR, writing
    // nothing.
    if (!buffers.has_value()) continue;
    std::uint64_t offset = request.sector * kBlkSectorBytes;
    for (std::span<const std::byte> buffer : *buffers) {
      RETURN_IF_ERROR(store_->Write(index, offset, buffer));
      offset += buffer.size();
    }
  }
  writes_in_flight_.clear();
  return absl::OkStatus();
}

std::uint8_t VhostUserBlk::ExecuteReadWrite(const Request &request,
                                            std::uint32_t &written) {
  bool in = request.type == kBlkIn;
  // Everything is checked before the image is touched.
  std::optional<std::vector<std::span<std::byte>>> buffers = Buffers(request);
  if (!buffers.has_value()) return kStatusIoErr;
  std::uint64_t total = 0;
  std::uint64_t offset = request.sector * kBlkSectorBytes;
  for (std::span<std::byte> buffer : *buffers) {
    total += buffer.size();
    absl::Status status = in ? store_->Read(offset, buffer)
                             : store_->Write(request.index, offset, buffer);
    if (status.ok()) {
      offset += buffer.size();
      continue;
    }
    return kStatusIoErr;
  }
  if (in) written = static_cast<std::uint32_t>(total);
  return kStatusOk;
}

std::uint8_t VhostUserBlk::ExecuteGetId(const Request &request,
                                        std::uint32_t &written) {
  if (request.data.size() != 1 || !request.data[0].device_writes) {
    return kStatusIoErr;
  }
  std::optional<std::span<std::byte>> bytes =
      Lookup(request.data[0].addr, request.data[0].len, false);
  if (!bytes.has_value()) return kStatusIoErr;
  std::size_t count = std::min(bytes->size(), kIdBytes);
  std::vector<std::byte> id(kIdBytes);
  std::ranges::copy(std::as_bytes(std::span(std::string_view(kDeviceId))),
                    id.begin());
  std::ranges::copy(std::span(id).first(count), bytes->begin());
  written = static_cast<std::uint32_t>(count);
  return kStatusOk;
}

std::uint8_t VhostUserBlk::Execute(const Request &request,
                                   std::uint32_t &written) {
  if (request.malformed) return kStatusIoErr;
  switch (request.type) {
    case kBlkIn:
    case kBlkOut:
      return ExecuteReadWrite(request, written);
    case kBlkFlush:
      return store_->Flush(request.flush_point).ok() ? kStatusOk : kStatusIoErr;
    case kBlkGetId:
      return ExecuteGetId(request, written);
    default:
      return kStatusUnsupp;
  }
}

absl::Status VhostUserBlk::Complete(const Request &request) {
  --requests_in_flight_;
  writes_in_flight_.erase(request.index);
  logged_.erase(request.index);
  Log("TT-REQ", request, absl::StrCat(" complete_ns=", controller_->now()));
  // Requests that waited for this one are queued behind it, at this time.
  if (schedule_ != nullptr) RETURN_IF_ERROR(schedule_->Complete(request.index));
  std::uint32_t written = 0;
  std::uint8_t status = Execute(request, written);
  std::uint32_t used_len = 0;
  if (request.status.has_value()) {
    // A status the device cannot write leaves the guest an empty completion.
    std::optional<std::span<std::byte>> bytes =
        Lookup(request.status->addr, 1, false);
    if (bytes.has_value()) {
      StoreLe<std::uint8_t>(*bytes, 0, status);
      used_len = written + 1;
    }
  }
  // struct vring_used: flags, idx, ring[] of {id, len}.
  ASSIGN_OR_RETURN(std::span<std::byte> used,
                   Translate(used_addr_, UsedAreaBytes(queue_size_), true));
  std::uint64_t slot = used_idx_ % queue_size_;
  std::size_t entry = kRingHeaderBytes + (kUsedEntryBytes * slot);
  StoreLe<std::uint32_t>(used, entry, request.head);
  StoreLe<std::uint32_t>(used, entry + kUsedLenOffset, used_len);
  std::atomic_thread_fence(std::memory_order_release);
  StoreLe<std::uint16_t>(used, kRingIdxOffset, ++used_idx_);
  std::atomic_thread_fence(std::memory_order_seq_cst);
  // The call wakes the guest, whose handler asks the controller for the
  // time: the controller must not run the guest until the reply
  // (TimeTravelController::Hold).
  ++calls_in_flight_;
  controller_->Hold();
  std::vector<std::byte> call;
  AppendLe<std::uint32_t>(call, 0);
  AppendLe<std::uint32_t>(call, 0);
  return link_->SendBackendRequest(
      {.request = kVhostUserSlaveVringCall,
       .flags = kVhostUserVersion | kVhostUserFlagNeedReply,
       .payload = std::move(call),
       .fds = {}});
}

absl::Status VhostUserBlk::HandleBackendReply(const VhostUserMessage &message) {
  if (message.request != kVhostUserSlaveVringCall ||
      message.flags != (kVhostUserVersion | kVhostUserFlagReply) ||
      message.payload.size() != kIntegerPayloadBytes) {
    return absl::InvalidArgumentError(
        absl::StrCat("not the reply to a SLAVE_VRING_CALL: request ",
                     message.request, ", flags ", message.flags));
  }
  if (calls_in_flight_ == 0) {
    return absl::FailedPreconditionError("a reply with no call outstanding");
  }
  --calls_in_flight_;
  // After the cut the controller runs the guest no more.
  if (PoweredOff()) return absl::OkStatus();
  // Released even when the guest refused the call: it is not left stopped.
  RETURN_IF_ERROR(controller_->Release());
  if (LoadLe<std::uint64_t>(message.payload, 0) != 0) {
    return absl::InternalError("the guest did not accept the vring call");
  }
  return absl::OkStatus();
}

}  // namespace dcfs
