// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of the vhost-user-blk device (row F1540, step 5) against a fake
// driver: messages are built the way arch/um/drivers/virtio_uml.c (Linux
// v6.18.0) builds them, guest memory is a buffer, and the time-travel
// controller is the real one behind a scripted guest. No UML, no socket.
#include "test/qemu/vhost_user_blk.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/request_schedule.h"
#include "test/qemu/time_travel_controller.h"
#include "test/qemu/time_travel_message.h"
#include "test/qemu/vhost_user_blk_wire.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;

using Bytes = std::vector<std::byte>;

// vhost_user.h: flags and requests.
constexpr std::uint32_t kVersion = 1;
constexpr std::uint32_t kReplyFlag = 4;
constexpr std::uint32_t kNeedReply = 8;
constexpr std::uint32_t kGetFeatures = 1;
constexpr std::uint32_t kSetFeatures = 2;
constexpr std::uint32_t kSetOwner = 3;
constexpr std::uint32_t kSetMemTable = 5;
constexpr std::uint32_t kSetVringNum = 8;
constexpr std::uint32_t kSetVringAddr = 9;
constexpr std::uint32_t kSetVringBase = 10;
constexpr std::uint32_t kGetVringBase = 11;
constexpr std::uint32_t kGetProtocolFeatures = 15;
constexpr std::uint32_t kSetProtocolFeatures = 16;
constexpr std::uint32_t kSetVringEnable = 18;
constexpr std::uint32_t kSetSlaveReqFd = 21;
constexpr std::uint32_t kGetConfig = 24;
constexpr std::uint32_t kVringKick = 35;
constexpr std::uint32_t kSlaveVringCall = 4;
constexpr std::uint32_t kUnknownRequest = 99;

// Feature bit numbers: vhost_user.h, virtio_config.h, virtio_ring.h,
// virtio_blk.h.
constexpr std::uint64_t Bit(int n) { return std::uint64_t{1} << n; }
constexpr int kBitProtocolFeatures = 30;
constexpr int kBitVersion1 = 32;
constexpr int kBitIndirect = 28;
constexpr int kBitFlush = 9;
constexpr int kBitBlkSize = 6;
constexpr int kBitSegMax = 2;
constexpr int kBitSizeMax = 1;
constexpr int kBitMq = 0;
constexpr int kBitReplyAck = 3;
constexpr int kBitSlaveReq = 5;
constexpr int kBitConfig = 9;
constexpr int kBitInband = 14;
constexpr std::uint64_t kOfferedFeatures =
    Bit(kBitProtocolFeatures) | Bit(kBitVersion1) | Bit(kBitIndirect) |
    Bit(kBitFlush) | Bit(kBitBlkSize) | Bit(kBitSegMax) | Bit(kBitSizeMax);
constexpr std::uint64_t kAllProtocolFeatures =
    Bit(kBitReplyAck) | Bit(kBitSlaveReq) | Bit(kBitConfig) | Bit(kBitInband);

// virtio_blk.h and virtio_ring.h.
constexpr std::uint32_t kIn = 0;
constexpr std::uint32_t kOut = 1;
constexpr std::uint32_t kFlush = 4;
constexpr std::uint32_t kGetId = 8;
constexpr std::uint32_t kDiscard = 11;
constexpr std::uint8_t kOk = 0;
constexpr std::uint8_t kIoErr = 1;
constexpr std::uint8_t kUnsupp = 2;
constexpr std::uint16_t kNext = 1;
constexpr std::uint16_t kWrite = 2;
constexpr std::uint16_t kIndirect = 4;
constexpr std::uint64_t kSector = 512;
constexpr std::uint32_t kSectorLen = 512;
constexpr std::uint32_t kIdBytes = 20;
constexpr std::uint64_t kDescBytes = 16;
constexpr std::uint32_t kBlkHeaderBytes = 16;
constexpr std::uint64_t kDescLenAt = 8;
constexpr std::uint64_t kDescFlagsAt = 12;
constexpr std::uint64_t kDescNextAt = 14;
constexpr std::uint64_t kHeaderSectorAt = 8;
constexpr std::uint64_t kRingIdxAt = 2;
constexpr std::uint64_t kRingEntriesAt = 4;
constexpr std::uint64_t kAvailEntryBytes = 2;
constexpr std::uint64_t kUsedEntryBytes = 8;
constexpr std::uint64_t kUsedLenAt = 4;
// What a status byte holds until the device writes it.
constexpr std::uint8_t kUnwritten = 0xee;

// The fake guest's memory: a 64 KiB buffer at guest address kGuest and a
// small second region at kSecond.
constexpr std::uint64_t kGuest = 0x100000;
constexpr std::uint64_t kSecond = 0x200000;
constexpr std::uint64_t kBufferBytes = 0x10000;
constexpr std::uint64_t kSecondBytes = 0x1000;
constexpr std::uint32_t kQueueSize = 16;
constexpr std::uint64_t kDesc = kGuest;
constexpr std::uint64_t kAvail = kGuest + 0x200;
constexpr std::uint64_t kUsed = kGuest + 0x400;
constexpr std::uint64_t kHeaders = kGuest + 0x1000;
constexpr std::uint64_t kStatuses = kGuest + 0x1800;
constexpr std::uint64_t kIndirectTable = kGuest + 0x1c00;
constexpr std::uint64_t kIndirectHeader = kHeaders + 0x190;
constexpr std::uint64_t kIndirectStatus = kStatuses + 0x28;
constexpr std::uint64_t kData = kGuest + 0x2000;
constexpr std::uint64_t kNowhere = 0x900000;
constexpr int kFd = 7;
constexpr int kSecondFd = 8;
constexpr int kRequestFd = 9;

constexpr std::uint64_t kImageSectors = 64;
constexpr std::uint64_t kPatternStride = 7;
constexpr std::uint64_t kEpoch = 1'700'000'000'000'000'000;
constexpr std::uint64_t kKickTime = 1000;
constexpr std::uint64_t kIdleUntil = 100'000;
// Further sector-sized buffers of the data region, for tests with several
// requests.
constexpr std::uint64_t kDataSector4 = kData + (4 * kSector);
constexpr std::uint64_t kDataSector6 = kData + (6 * kSector);
constexpr VhostUserBlkLatencies kLatencies = {
    .read_ns = 1000, .write_ns = 2000, .flush_ns = 5000, .get_id_ns = 10};

// struct vhost_user_config: offset, size, flags, then the buffer; the
// virtio_blk_config bytes the guest reads, in the pieces it reads them.
constexpr std::uint32_t kConfigHeaderBytes = 12;
constexpr std::uint32_t kConfigPiece = 4;
constexpr std::uint32_t kConfigBytes = 24;
constexpr std::uint32_t kSizeMaxAt = 8;
// One page: no segment is bigger than a page, so physically adjacent pages
// never merge and a request of 254 segments is at most 254 pages.
constexpr std::uint32_t kSizeMax = 4096;
constexpr std::uint32_t kSegMaxAt = 12;
// What a default QEMU virtio-blk offers for a queue of 256 entries, the
// guest's: 256 - 2 (hw/block/virtio-blk.c, virtio_blk_update_config).
constexpr std::uint32_t kSegMax = 254;
constexpr std::uint32_t kBlkSizeAt = 20;
constexpr std::uint32_t kPastTheEnd = 24;

class Builder {
 public:
  Builder &U32(std::uint32_t v) { return Put(v); }
  Builder &U64(std::uint64_t v) { return Put(v); }
  Builder &Zeros(std::size_t n) {
    bytes_.insert(bytes_.end(), n, std::byte{0});
    return *this;
  }
  Bytes Build() const { return bytes_; }

 private:
  template <typename T>
  Builder &Put(T v) {
    auto raw = std::bit_cast<std::array<std::byte, sizeof(T)>>(v);
    bytes_.insert(bytes_.end(), raw.begin(), raw.end());
    return *this;
  }
  Bytes bytes_;
};

template <typename T>
T Load(const Bytes &bytes, std::size_t offset) {
  T v{};
  if (offset + sizeof v > bytes.size()) {
    ADD_FAILURE() << "payload of " << bytes.size() << " bytes has no field at "
                  << offset;
    return v;
  }
  return LoadLe<T>(bytes, offset);
}

bool Same(std::span<const std::byte> a, std::span<const std::byte> b) {
  return std::ranges::equal(a, b);
}

struct Wire {
  using Step = std::variant<TimeTravelMessage, absl::AnyInvocable<void()>>;
  std::deque<Step> steps;
  std::vector<TimeTravelMessage> to_guest;
  // Called when the steps run out; true if it did something.
  absl::AnyInvocable<bool()> when_idle;
};

class ScriptedLink : public TimeTravelLink {
 public:
  explicit ScriptedLink(Wire *wire) : wire_(wire) {}
  absl::StatusOr<TimeTravelMessage> Receive() override {
    for (;;) {
      if (wire_->steps.empty()) {
        if (wire_->when_idle && wire_->when_idle()) continue;
        return absl::UnavailableError("closed");
      }
      Wire::Step step = std::move(wire_->steps.front());
      wire_->steps.pop_front();
      if (auto *message = std::get_if<TimeTravelMessage>(&step)) {
        return *message;
      }
      std::get<absl::AnyInvocable<void()>>(step)();
    }
  }
  absl::Status Send(const TimeTravelMessage &message) override {
    wire_->to_guest.push_back(message);
    return absl::OkStatus();
  }
  absl::Status SendStartAck(const TimeTravelMessage &ack,
                            std::span<const std::byte>) override {
    wire_->to_guest.push_back(ack);
    return absl::OkStatus();
  }

 private:
  Wire *wire_;
};

class FakeImage : public BlockStore {
 public:
  FakeImage() : bytes(kImageSectors * kSector) {
    for (std::size_t i = 0; i < bytes.size(); ++i) {
      bytes[i] = static_cast<std::byte>((i * kPatternStride) + (i / kSector));
    }
  }
  std::uint64_t size_bytes() const override { return bytes.size(); }
  absl::Status Read(std::uint64_t offset, std::span<std::byte> out) override {
    if (fail) return absl::DataLossError("read");
    std::ranges::copy(std::span(bytes).subspan(offset, out.size()),
                      out.begin());
    return absl::OkStatus();
  }
  absl::Status Write(std::uint64_t /*request*/, std::uint64_t offset,
                     std::span<const std::byte> data) override {
    if (fail) return absl::DataLossError("write");
    ++writes;
    std::ranges::copy(data, std::span(bytes).subspan(offset).begin());
    return absl::OkStatus();
  }
  // The writes taken so far: what each flush was asked to make stable.
  std::uint64_t FlushPoint() const override { return writes; }
  absl::Status Flush(std::uint64_t point) override {
    ++flushes;
    flush_points.push_back(point);
    if (fail_flush) return absl::DataLossError("flush");
    return absl::OkStatus();
  }
  std::span<const std::byte> Sectors(std::uint64_t first,
                                     std::uint64_t count) const {
    return std::span(bytes).subspan(first * kSector, count * kSector);
  }
  Bytes bytes;
  bool fail = false;
  bool fail_flush = false;
  std::uint64_t writes = 0;
  int flushes = 0;
  std::vector<std::uint64_t> flush_points;
};

// back() of an empty list is a failure of the test, not a crash.
struct Replies : std::vector<VhostUserMessage> {
  const VhostUserMessage &back() const {
    static const VhostUserMessage kNone;
    if (empty()) ADD_FAILURE() << "the device sent no reply";
    return empty() ? kNone : std::vector<VhostUserMessage>::back();
  }
};

struct Call {
  VhostUserMessage message;
  std::uint64_t now;
};

// The guest's side of both sockets, and its memory.
// Both bases are interfaces; their destructors are out of line, which
// misc-multiple-inheritance counts as an implementation.
// NOLINTNEXTLINE(misc-multiple-inheritance)
class FakeDriver : public VhostUserLink, public GuestMemory {
 public:
  FakeDriver() : buffer(kBufferBytes), second(kSecondBytes) {}
  absl::Status Reply(const VhostUserMessage &message) override {
    replies.push_back(message);
    return absl::OkStatus();
  }
  absl::Status SendBackendRequest(const VhostUserMessage &message) override {
    calls.push_back({.message = message, .now = clock()});
    return absl::OkStatus();
  }
  absl::StatusOr<std::span<std::byte>> Map(int fd, std::uint64_t offset,
                                           std::uint64_t size) override {
    Bytes &target = fd == kFd ? buffer : second;
    if (fd != kFd && fd != kSecondFd) return absl::NotFoundError("fd");
    if (offset + size > target.size()) return absl::OutOfRangeError("size");
    return std::span<std::byte>(target).subspan(offset, size);
  }
  std::span<std::byte> At(std::uint64_t gpa, std::uint64_t len) {
    // The second region starts `second_offset` bytes into its file.
    if (gpa >= kSecond) {
      return std::span<std::byte>(second).subspan(
          second_offset + (gpa - kSecond), len);
    }
    return std::span<std::byte>(buffer).subspan(gpa - kGuest, len);
  }
  template <typename T>
  void Poke(std::uint64_t gpa, T v) {
    StoreLe<T>(At(gpa, sizeof v), 0, v);
  }
  template <typename T>
  T Peek(std::uint64_t gpa) {
    return LoadLe<T>(At(gpa, sizeof(T)), 0);
  }

  Bytes buffer;
  Bytes second;
  std::uint64_t second_offset = 0;
  Replies replies;
  std::vector<Call> calls;
  absl::AnyInvocable<std::uint64_t()> clock;
};

struct Seg {
  std::uint64_t addr;
  std::uint32_t len;
};

// A sector-sized buffer at `addr`.
Seg Buf(std::uint64_t addr, std::uint32_t len = kSectorLen) {
  return {.addr = addr, .len = len};
}

struct Submitted {
  std::uint16_t head;
  std::uint64_t status_addr;
};

class DeviceTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(controller_,
                         TimeTravelController::Create(
                             std::make_unique<ScriptedLink>(&wire_), kEpoch));
    driver_.clock = [this] { return controller_->now(); };
    ASSERT_OK_AND_ASSIGN(device_,
                         VhostUserBlk::Create(&driver_, &driver_, &image_,
                                              controller_.get(), kLatencies));
  }

  absl::Status Send(std::uint32_t request, Bytes payload = {},
                    std::vector<int> fds = {},
                    std::uint32_t flags = kVersion | kNeedReply) {
    return device_->HandleMessage({.request = request,
                                   .flags = flags,
                                   .payload = std::move(payload),
                                   .fds = std::move(fds)});
  }
  absl::Status SendState(std::uint32_t request, std::uint32_t index,
                         std::uint32_t num) {
    return Send(request, Builder().U32(index).U32(num).Build());
  }
  absl::Status SendU64(std::uint32_t request, std::uint64_t value) {
    return Send(request, Builder().U64(value).Build());
  }
  // A request whose answer is the reply, so with no REPLY_ACK of its own.
  absl::Status Get(std::uint32_t request, Bytes payload = {}) {
    return Send(request, std::move(payload), {}, kVersion);
  }
  absl::Status GetConfigPiece(std::uint32_t offset, std::uint32_t size) {
    return Get(kGetConfig,
               Builder().U32(offset).U32(size).U32(0).Zeros(size).Build());
  }
  absl::Status SetVringAddress(std::uint64_t desc, std::uint64_t avail = kAvail,
                               std::uint64_t used = kUsed) {
    return Send(
        kSetVringAddr,
        Builder().U32(0).U32(0).U64(desc).U64(used).U64(avail).U64(0).Build());
  }

  // What virtio_uml does at probe (vhost_user_init, vu_find_vqs). The second
  // region maps the fake's buffer from `second_mmap_offset`.
  void Handshake(std::uint64_t second_mmap_offset = 0) {
    driver_.second_offset = second_mmap_offset;
    ASSERT_THAT(SendU64(kSetProtocolFeatures, kAllProtocolFeatures), IsOk());
    ASSERT_THAT(Send(kSetOwner), IsOk());
    ASSERT_THAT(Send(kSetSlaveReqFd, {}, {kRequestFd}), IsOk());
    ASSERT_THAT(Send(kSetMemTable,
                     Builder()
                         .U32(2)
                         .U32(0)
                         .U64(kGuest)
                         .U64(kBufferBytes)
                         .U64(kGuest)
                         .U64(0)
                         .U64(kSecond)
                         .U64(kSecondBytes - second_mmap_offset)
                         .U64(kSecond)
                         .U64(second_mmap_offset)
                         .Build(),
                     {kFd, kSecondFd}),
                IsOk());
    ASSERT_THAT(SendState(kSetVringNum, 0, kQueueSize), IsOk());
    ASSERT_THAT(SendState(kSetVringBase, 0, 0), IsOk());
    ASSERT_THAT(SetVringAddress(kDesc), IsOk());
    ASSERT_THAT(SendState(kSetVringEnable, 0, 1), IsOk());
  }

  void SetDesc(std::uint32_t i, std::uint64_t addr, std::uint32_t len,
               std::uint16_t flags, std::uint16_t next = 0) {
    std::uint64_t at = kDesc + (kDescBytes * i);
    driver_.Poke<std::uint64_t>(at, addr);
    driver_.Poke<std::uint32_t>(at + kDescLenAt, len);
    driver_.Poke<std::uint16_t>(at + kDescFlagsAt, flags);
    driver_.Poke<std::uint16_t>(at + kDescNextAt, next);
  }
  void Publish(std::uint16_t head) {
    auto idx = driver_.Peek<std::uint16_t>(kAvail + kRingIdxAt);
    std::uint64_t slot = idx % kQueueSize;
    driver_.Poke<std::uint16_t>(
        kAvail + kRingEntriesAt + (kAvailEntryBytes * slot), head);
    driver_.Poke<std::uint16_t>(kAvail + kRingIdxAt, idx + 1);
  }
  // header, data..., status as one chain, put on the avail ring.
  Submitted Submit(std::uint32_t type, std::uint64_t sector,
                   const std::vector<Seg> &data) {
    std::uint16_t head = next_desc_;
    std::uint64_t header = kHeaders + (kDescBytes * head);
    driver_.Poke<std::uint32_t>(header, type);
    driver_.Poke<std::uint64_t>(header + kHeaderSectorAt, sector);
    SetDesc(next_desc_, header, kBlkHeaderBytes, kNext, next_desc_ + 1);
    ++next_desc_;
    for (const Seg &seg : data) {
      SetDesc(next_desc_, seg.addr, seg.len,
              (type == kOut ? 0 : kWrite) | kNext, next_desc_ + 1);
      ++next_desc_;
    }
    std::uint64_t status = kStatuses + head;
    driver_.Poke<std::uint8_t>(status, kUnwritten);
    SetDesc(next_desc_++, status, 1, kWrite);
    Publish(head);
    return {.head = head, .status_addr = status};
  }
  absl::Status Kick() { return SendState(kVringKick, 0, 0); }

  // One entry of an indirect table.
  struct Entry {
    std::uint64_t addr;
    std::uint32_t len;
    std::uint16_t flags;
    std::uint16_t next;
  };
  // The guest's multi-segment request (virtqueue_add_split): a table of
  // header, one data buffer and status, read from `sector`.
  std::vector<Entry> IndirectEntries(std::uint64_t sector) {
    driver_.Poke<std::uint8_t>(kIndirectStatus, kUnwritten);
    driver_.Poke<std::uint32_t>(kIndirectHeader, kIn);
    driver_.Poke<std::uint64_t>(kIndirectHeader + kHeaderSectorAt, sector);
    return {
        {.addr = kIndirectHeader,
         .len = kBlkHeaderBytes,
         .flags = kNext,
         .next = 1},
        {.addr = kData, .len = kSectorLen, .flags = kNext | kWrite, .next = 2},
        {.addr = kIndirectStatus, .len = 1, .flags = kWrite, .next = 0}};
  }
  // Writes `entries` to the table and puts descriptor 0, pointing at it with
  // `table_len` bytes, on the avail ring.
  void PublishIndirect(const std::vector<Entry> &entries,
                       std::uint32_t table_len, std::uint16_t head_flags) {
    for (std::uint64_t i = 0; i < entries.size(); ++i) {
      std::uint64_t at = kIndirectTable + (kDescBytes * i);
      driver_.Poke<std::uint64_t>(at, entries[i].addr);
      driver_.Poke<std::uint32_t>(at + kDescLenAt, entries[i].len);
      driver_.Poke<std::uint16_t>(at + kDescFlagsAt, entries[i].flags);
      driver_.Poke<std::uint16_t>(at + kDescNextAt, entries[i].next);
    }
    SetDesc(0, kIndirectTable, table_len, head_flags);
    Publish(0);
  }

  std::uint16_t UsedIdx() {
    return driver_.Peek<std::uint16_t>(kUsed + kRingIdxAt);
  }
  std::pair<std::uint32_t, std::uint32_t> Used(std::uint64_t slot) {
    std::uint64_t at = kUsed + kRingEntriesAt + (kUsedEntryBytes * slot);
    return {driver_.Peek<std::uint32_t>(at),
            driver_.Peek<std::uint32_t>(at + kUsedLenAt)};
  }
  // The heads of the first `count` used entries, in used-ring order.
  std::vector<std::uint32_t> UsedHeads(std::size_t count) {
    std::vector<std::uint32_t> heads;
    heads.reserve(count);
    for (std::size_t slot = 0; slot < count; ++slot) {
      heads.push_back(Used(slot).first);
    }
    return heads;
  }
  std::uint8_t Status(const Submitted &s) {
    return driver_.Peek<std::uint8_t>(s.status_addr);
  }
  std::span<const std::byte> GuestBytes(std::uint64_t gpa, std::uint64_t len) {
    return driver_.At(gpa, len);
  }

  // The guest's reply to one SLAVE_VRING_CALL, as vhost_user_reply sends it.
  absl::Status ReplyToCall(std::uint64_t value = 0) {
    return device_->HandleBackendReply({.request = kSlaveVringCall,
                                        .flags = kVersion | kReplyFlag,
                                        .payload = Builder().U64(value).Build(),
                                        .fds = {}});
  }

  // The guest's next message: each takes the next seq, from 1.
  TimeTravelMessage Message(TimeTravelOp op, std::uint64_t time = 0) {
    return {.op = op, .seq = guest_seq_++, .time = time};
  }

  // Serves a guest that starts, then idles until `until`, answering each call
  // and acknowledging the RUN that follows.
  void Idle(std::uint64_t until = kIdleUntil) {
    wire_.steps.emplace_back(Message(TimeTravelOp::kStart));
    if (kick_at_start_ != nullptr) {
      wire_.steps.emplace_back(Message(TimeTravelOp::kUpdate, kKickTime));
      wire_.steps.emplace_back(std::move(kick_at_start_));
    }
    wire_.steps.emplace_back(Message(TimeTravelOp::kRequest, until));
    wire_.steps.emplace_back(Message(TimeTravelOp::kWait));
    wire_.when_idle = [this] {
      if (replied_ < driver_.calls.size()) {
        if (before_reply_ != nullptr) before_reply_();
        ++replied_;
        EXPECT_EQ(ReplyToCall(reply_value_).code(), reply_code_);
        return true;
      }
      if (!run_acked_ && !wire_.to_guest.empty() &&
          wire_.to_guest.back().op == TimeTravelOp::kRun) {
        run_acked_ = true;
        wire_.steps.emplace_back(TimeTravelMessage{
            .op = TimeTravelOp::kAck, .seq = kRunSeq, .time = 0});
        return true;
      }
      return false;
    };
    EXPECT_THAT(controller_->Run(),
                StatusIs(absl::StatusCode::kUnavailable, "closed"));
  }

  static constexpr std::uint32_t kRunSeq = 1;

  Wire wire_;
  FakeDriver driver_;
  FakeImage image_;
  std::unique_ptr<TimeTravelController> controller_;
  std::unique_ptr<VhostUserBlk> device_;
  std::uint16_t next_desc_ = 0;
  std::uint32_t guest_seq_ = 1;
  absl::AnyInvocable<void()> kick_at_start_;
  absl::AnyInvocable<void()> before_reply_;
  std::size_t replied_ = 0;
  bool run_acked_ = false;
  std::uint64_t reply_value_ = 0;
  absl::StatusCode reply_code_ = absl::StatusCode::kOk;
  Submitted late_read_ = {.head = 0, .status_addr = 0};
  Submitted late_flush_ = {.head = 0, .status_addr = 0};
  int replies_checked_ = 0;
  std::uint32_t submitted_ = 0;
};

TEST_F(DeviceTest, CreateRefusesANullPart) {
  EXPECT_THAT(VhostUserBlk::Create(nullptr, &driver_, &image_,
                                   controller_.get(), kLatencies),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST_F(DeviceTest, FeaturesOfferProtocolFeaturesFlushBlockSizeAndIndirect) {
  ASSERT_THAT(Get(kGetFeatures), IsOk());
  const VhostUserMessage &reply = driver_.replies.back();
  EXPECT_EQ(reply.request, kGetFeatures);
  EXPECT_EQ(reply.flags, kVersion | kReplyFlag);
  EXPECT_EQ(Load<std::uint64_t>(reply.payload, 0), kOfferedFeatures);
  EXPECT_EQ(driver_.replies.size(), 1);  // GET replies are not also ACKed
}

TEST_F(DeviceTest, ProtocolFeaturesAreTheFourTheGuestUses) {
  ASSERT_THAT(Get(kGetProtocolFeatures), IsOk());
  EXPECT_EQ(Load<std::uint64_t>(driver_.replies.back().payload, 0),
            kAllProtocolFeatures);
}

TEST_F(DeviceTest, ProtocolFeaturesWithoutInbandNotificationsAreRefused) {
  EXPECT_THAT(SendU64(kSetProtocolFeatures,
                      Bit(kBitReplyAck) | Bit(kBitSlaveReq) | Bit(kBitConfig)),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("INBAND_NOTIFICATIONS")));
}

TEST_F(DeviceTest, ProtocolFeaturesWithoutBackendRequestsAreRefused) {
  EXPECT_THAT(
      SendU64(kSetProtocolFeatures, Bit(kBitReplyAck) | Bit(kBitInband)),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("SLAVE_REQ")));
}

TEST_F(DeviceTest, ProtocolFeaturesNotOfferedAreRefused) {
  EXPECT_THAT(SendU64(kSetProtocolFeatures, Bit(kBitMq) | kAllProtocolFeatures),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST_F(DeviceTest, FeaturesNotOfferedAreRefused) {
  EXPECT_THAT(SendU64(kSetFeatures, Bit(kBitReplyAck)),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(SendU64(kSetFeatures, Bit(kBitProtocolFeatures) | Bit(kBitFlush)),
              IsOk());
}

TEST_F(DeviceTest, ARequestForAReplyIsAnsweredWithZeroAndOtherwiseNot) {
  ASSERT_THAT(Send(kSetOwner), IsOk());
  ASSERT_EQ(driver_.replies.size(), 1);
  EXPECT_EQ(driver_.replies[0].flags, kVersion | kReplyFlag);
  EXPECT_EQ(Load<std::uint64_t>(driver_.replies[0].payload, 0), 0);
  ASSERT_THAT(Get(kSetOwner), IsOk());
  EXPECT_EQ(driver_.replies.size(), 1);
}

TEST_F(DeviceTest, ARequestTheDeviceDoesNotKnowIsUnimplemented) {
  EXPECT_THAT(Send(kUnknownRequest),
              StatusIs(absl::StatusCode::kUnimplemented));
}

TEST_F(DeviceTest, ConfigIsReadInFourBytePiecesAsTheGuestReadsIt) {
  for (std::uint32_t size = kConfigPiece; size <= kConfigBytes;
       size += kConfigPiece) {
    ASSERT_THAT(GetConfigPiece(0, size), IsOk());
    const VhostUserMessage &reply = driver_.replies.back();
    ASSERT_EQ(reply.payload.size(), kConfigHeaderBytes + size);
    EXPECT_EQ(Load<std::uint32_t>(reply.payload, kConfigPiece), size);
    EXPECT_EQ(Load<std::uint32_t>(reply.payload, kConfigHeaderBytes),
              kImageSectors);
    if (size >= kSizeMaxAt + kConfigPiece) {
      EXPECT_EQ(
          Load<std::uint32_t>(reply.payload, kConfigHeaderBytes + kSizeMaxAt),
          kSizeMax);
    }
    if (size >= kSegMaxAt + kConfigPiece) {
      EXPECT_EQ(
          Load<std::uint32_t>(reply.payload, kConfigHeaderBytes + kSegMaxAt),
          kSegMax);
    }
    if (size == kConfigBytes) {
      EXPECT_EQ(
          Load<std::uint32_t>(reply.payload, kConfigHeaderBytes + kBlkSizeAt),
          kSector);
    }
  }
}

TEST_F(DeviceTest, ConfigPastItsEndIsShortAndAtItsEndEmpty) {
  ASSERT_THAT(GetConfigPiece(kBlkSizeAt, 2 * kConfigPiece), IsOk());
  EXPECT_EQ(Load<std::uint32_t>(driver_.replies.back().payload, kConfigPiece),
            kConfigPiece);
  EXPECT_EQ(
      Load<std::uint32_t>(driver_.replies.back().payload, kConfigHeaderBytes),
      kSector);
  ASSERT_THAT(GetConfigPiece(kPastTheEnd, 2 * kConfigPiece), IsOk());
  EXPECT_EQ(driver_.replies.back().payload.size(), kConfigHeaderBytes);
}

TEST_F(DeviceTest, ConfigWhoseBufferDisagreesWithItsSizeIsRefused) {
  EXPECT_THAT(Send(kGetConfig, Builder()
                                   .U32(0)
                                   .U32(2 * kConfigPiece)
                                   .U32(0)
                                   .Zeros(kConfigPiece)
                                   .Build()),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST_F(DeviceTest, MemTableWithAnFdMissingIsRefused) {
  EXPECT_THAT(Send(kSetMemTable, Builder()
                                     .U32(1)
                                     .U32(0)
                                     .U64(kGuest)
                                     .U64(kBufferBytes)
                                     .U64(kGuest)
                                     .U64(0)
                                     .Build()),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST_F(DeviceTest, VringStateOfAnotherQueueOrANonPowerOfTwoSizeIsRefused) {
  constexpr std::uint32_t kNotAPowerOfTwo = 12;
  EXPECT_THAT(SendState(kSetVringNum, 1, kQueueSize),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(SendState(kSetVringNum, 0, kNotAPowerOfTwo),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST_F(DeviceTest, ARingOutsideTheGuestsMemoryIsRefused) {
  Handshake();
  // InvalidArgument, a guest's protocol error: OutOfRange is the end of the
  // guest's time-travel socket, which the host program takes as a clean run.
  EXPECT_THAT(SetVringAddress(kNowhere),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST_F(DeviceTest, AKickBeforeTheRingIsSetUpIsRefused) {
  EXPECT_THAT(Kick(), StatusIs(absl::StatusCode::kFailedPrecondition));
}

TEST_F(DeviceTest, GetVringBaseReturnsTheAvailIndexAndStopsTheRing) {
  Handshake();
  Submit(kFlush, 0, {});
  ASSERT_THAT(Kick(), IsOk());
  ASSERT_THAT(Get(kGetVringBase, Builder().U32(0).U32(0).Build()), IsOk());
  EXPECT_EQ(Load<std::uint32_t>(driver_.replies.back().payload, kConfigPiece),
            1);
  EXPECT_THAT(Kick(), StatusIs(absl::StatusCode::kFailedPrecondition));
}

TEST_F(DeviceTest, ARingBaseTheGuestSetsIsWhereTheDeviceStarts) {
  constexpr std::uint32_t kBase = 5;
  Handshake();
  ASSERT_THAT(SendState(kSetVringBase, 0, kBase), IsOk());
  ASSERT_THAT(Get(kGetVringBase, Builder().U32(0).U32(0).Build()), IsOk());
  EXPECT_EQ(Load<std::uint32_t>(driver_.replies.back().payload, kConfigPiece),
            kBase);
}

TEST_F(DeviceTest, AReadThroughAThreeDescriptorChainReturnsTheImageBytes) {
  constexpr std::uint64_t kFirst = 3;
  Handshake();
  Submitted r = Submit(kIn, kFirst, {Buf(kData)});
  ASSERT_THAT(Kick(), IsOk());
  Idle();
  EXPECT_EQ(Status(r), kOk);
  EXPECT_EQ(UsedIdx(), 1);
  EXPECT_EQ(Used(0), std::make_pair(std::uint32_t{r.head}, kSectorLen + 1));
  EXPECT_TRUE(Same(image_.Sectors(kFirst, 1), GuestBytes(kData, kSector)));
}

TEST_F(DeviceTest, AWriteThenAReadReturnsWhatWasWritten) {
  constexpr std::uint64_t kTarget = 10;
  constexpr std::uint64_t kReadBack = kData + (2 * kSector);
  constexpr std::uint8_t kFill = 0x40;
  constexpr std::uint8_t kFillPeriod = 13;
  Handshake();
  for (std::uint64_t i = 0; i < kSector; ++i) {
    driver_.Poke<std::uint8_t>(
        kData + i, static_cast<std::uint8_t>(kFill + (i % kFillPeriod)));
  }
  Submitted w = Submit(kOut, kTarget, {Buf(kData)});
  ASSERT_THAT(Kick(), IsOk());
  // The guest reads once the write has completed (the read, with the shorter
  // latency, would otherwise pass it).
  before_reply_ = [this] {
    if (late_read_.status_addr != 0) return;
    late_read_ = Submit(kIn, kTarget, {Buf(kReadBack)});
    ASSERT_THAT(Kick(), IsOk());
  };
  Idle();
  EXPECT_EQ(Status(w), kOk);
  EXPECT_EQ(Status(late_read_), kOk);
  EXPECT_EQ(Used(0), std::make_pair(std::uint32_t{w.head}, 1u));
  EXPECT_EQ(Used(1),
            std::make_pair(std::uint32_t{late_read_.head}, kSectorLen + 1));
  EXPECT_TRUE(Same(GuestBytes(kData, kSector), GuestBytes(kReadBack, kSector)));
}

TEST_F(DeviceTest, AFlushFlushesTheImage) {
  Handshake();
  Submitted f = Submit(kFlush, 0, {});
  ASSERT_THAT(Kick(), IsOk());
  Idle();
  EXPECT_EQ(Status(f), kOk);
  EXPECT_EQ(image_.flushes, 1);
  EXPECT_EQ(Used(0), std::make_pair(std::uint32_t{f.head}, 1u));
}

// A flush makes stable the writes completed before it was submitted, and no
// later one (virtio: a write is stable once "a VIRTIO_BLK_T_FLUSH request is
// sent after the write is completed and is completed itself"). The first
// write completes, then the guest submits a flush and a second write; the
// second, faster, completes before the flush, which still covers one write.
TEST_F(DeviceTest, AFlushCoversTheWritesCompletedBeforeItWasSubmitted) {
  constexpr std::uint64_t kSecondSector = 2;
  Handshake();
  Submit(kOut, 1, {Buf(kData)});
  ASSERT_THAT(Kick(), IsOk());
  before_reply_ = [this] {
    if (late_flush_.status_addr != 0) return;
    late_flush_ = Submit(kFlush, 0, {});
    Submit(kOut, kSecondSector, {Buf(kData)});
    ASSERT_THAT(Kick(), IsOk());
  };
  Idle();
  EXPECT_EQ(Status(late_flush_), kOk);
  EXPECT_EQ(image_.writes, 2);
  EXPECT_THAT(image_.flush_points, ElementsAre(1));
}

TEST_F(DeviceTest, GetIdWritesTheDeviceId) {
  Handshake();
  Submitted g = Submit(kGetId, 0, {Buf(kData, kIdBytes)});
  ASSERT_THAT(Kick(), IsOk());
  Idle();
  EXPECT_EQ(Status(g), kOk);
  EXPECT_EQ(std::string(reinterpret_cast<const char *>(
                GuestBytes(kData, kIdBytes).data())),
            "dcfs-vhost-blk");
  EXPECT_EQ(Used(0).second, kIdBytes + 1);
}

TEST_F(DeviceTest, ARequestTypeTheDeviceDoesNotKnowIsUnsupported) {
  constexpr std::uint32_t kSmall = 16;
  Handshake();
  Submitted d = Submit(kDiscard, 0, {Buf(kData, kSmall)});
  ASSERT_THAT(Kick(), IsOk());
  Idle();
  EXPECT_EQ(Status(d), kUnsupp);
  EXPECT_EQ(UsedIdx(), 1);
}

TEST_F(DeviceTest, AnIndirectDescriptorIsFollowed) {
  constexpr std::uint64_t kSectorOfInterest = 5;
  constexpr std::uint32_t kEntries = 3;
  Handshake();
  // The chain's one descriptor points at a table of header, data, status.
  PublishIndirect(IndirectEntries(kSectorOfInterest), kEntries * kDescBytes,
                  kIndirect);
  ASSERT_THAT(Kick(), IsOk());
  Idle();
  EXPECT_EQ(driver_.Peek<std::uint8_t>(kIndirectStatus), kOk);
  EXPECT_TRUE(
      Same(image_.Sectors(kSectorOfInterest, 1), GuestBytes(kData, kSector)));
}

TEST_F(DeviceTest, AChainLongerThanEightDescriptorsIsServed) {
  constexpr std::uint64_t kFirst = 2;
  constexpr std::uint64_t kSegments = 10;
  Handshake();
  std::vector<Seg> data;
  data.reserve(kSegments);
  for (std::uint64_t i = 0; i < kSegments; ++i) {
    data.push_back(Buf(kData + (kSector * i)));
  }
  Submitted r = Submit(kIn, kFirst, data);
  ASSERT_THAT(Kick(), IsOk());
  Idle();
  EXPECT_EQ(Status(r), kOk);
  EXPECT_EQ(Used(0).second, (kSegments * kSector) + 1);
  EXPECT_TRUE(Same(image_.Sectors(kFirst, kSegments),
                   GuestBytes(kData, kSegments * kSector)));
}

TEST_F(DeviceTest, DataInTheSecondRegionIsReachable) {
  constexpr std::uint64_t kInRegion = 16;
  Handshake();
  Submitted r = Submit(kIn, 1, {Buf(kSecond + kInRegion)});
  ASSERT_THAT(Kick(), IsOk());
  Idle();
  EXPECT_EQ(Status(r), kOk);
  EXPECT_TRUE(
      Same(image_.Sectors(1, 1), GuestBytes(kSecond + kInRegion, kSector)));
}

TEST_F(DeviceTest, ADataAddressOutsideTheGuestsMemoryGetsIoErr) {
  constexpr std::uint64_t kLastBytes = 8;
  Handshake();
  Submitted w = Submit(kOut, 0, {Buf(kNowhere)});
  ASSERT_THAT(Kick(), IsOk());
  Submitted straddle =
      Submit(kIn, 0, {Buf(kSecond + kSecondBytes - kLastBytes)});
  ASSERT_THAT(Kick(), IsOk());
  Idle();
  EXPECT_EQ(Status(w), kIoErr);
  EXPECT_EQ(Status(straddle), kIoErr);
  EXPECT_EQ(image_.writes, 0);
  EXPECT_EQ(UsedIdx(), 2);
}

TEST_F(DeviceTest, AHeaderOutsideTheGuestsMemoryGetsIoErr) {
  Handshake();
  Submitted r = Submit(kIn, 0, {Buf(kData)});
  SetDesc(r.head, kNowhere, kBlkHeaderBytes, kNext, r.head + 1);
  ASSERT_THAT(Kick(), IsOk());
  Idle();
  EXPECT_EQ(Status(r), kIoErr);
}

TEST_F(DeviceTest, AStatusOutsideTheGuestsMemoryStillCompletes) {
  Handshake();
  Submitted r = Submit(kIn, 0, {Buf(kData)});
  SetDesc(r.head + 2, kNowhere, 1, kWrite);
  ASSERT_THAT(Kick(), IsOk());
  Idle();
  EXPECT_EQ(UsedIdx(), 1);
  EXPECT_EQ(Used(0), std::make_pair(std::uint32_t{r.head}, 0u));
}

TEST_F(DeviceTest, ASectorPastTheEndOfTheImageGetsIoErr) {
  Handshake();
  Submitted past = Submit(kIn, kImageSectors, {Buf(kData)});
  ASSERT_THAT(Kick(), IsOk());
  Submitted straddle =
      Submit(kOut, kImageSectors - 1, {Buf(kData, 2 * kSectorLen)});
  ASSERT_THAT(Kick(), IsOk());
  Idle();
  EXPECT_EQ(Status(past), kIoErr);
  EXPECT_EQ(Status(straddle), kIoErr);
  EXPECT_EQ(image_.writes, 0);
}

TEST_F(DeviceTest, ADescriptorLoopGetsAnEmptyCompletion) {
  Handshake();
  SetDesc(0, kHeaders, kBlkHeaderBytes, kNext, 0);
  Publish(0);
  ASSERT_THAT(Kick(), IsOk());
  Idle();
  EXPECT_EQ(UsedIdx(), 1);
  EXPECT_EQ(Used(0), std::make_pair(std::uint32_t{0}, 0u));
}

TEST_F(DeviceTest, ADataDescriptorInTheWrongDirectionGetsIoErr) {
  Handshake();
  Submitted r = Submit(kIn, 0, {Buf(kData)});
  // Not device-writable.
  SetDesc(r.head + 1, kData, kSectorLen, kNext, r.head + 2);
  ASSERT_THAT(Kick(), IsOk());
  Idle();
  EXPECT_EQ(Status(r), kIoErr);
}

TEST_F(DeviceTest, AFailedReadOrWriteOfTheImageGetsIoErr) {
  Handshake();
  image_.fail = true;
  Submitted r = Submit(kIn, 0, {Buf(kData)});
  Submitted w = Submit(kOut, 0, {Buf(kData)});
  ASSERT_THAT(Kick(), IsOk());
  Idle();
  EXPECT_EQ(Status(r), kIoErr);
  EXPECT_EQ(Status(w), kIoErr);
}

TEST_F(DeviceTest, AnAvailHeadBeyondTheQueueIsAProtocolError) {
  Handshake();
  Publish(kQueueSize);
  EXPECT_THAT(Kick(), StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST_F(DeviceTest, AKickIsAnsweredWithZeroOnceTheRequestsAreQueued) {
  Handshake();
  Submit(kIn, 0, {Buf(kData)});
  std::size_t before = driver_.replies.size();
  ASSERT_THAT(Kick(), IsOk());
  ASSERT_EQ(driver_.replies.size(), before + 1);
  EXPECT_EQ(Load<std::uint64_t>(driver_.replies.back().payload, 0), 0);
  EXPECT_EQ(UsedIdx(), 0);  // queued, not yet completed
  EXPECT_TRUE(driver_.calls.empty());
}

TEST_F(DeviceTest, CompletionsRunAtTheKickTimePlusTheLatencyInTimeOrder) {
  Handshake();
  Submitted flush = Submit(kFlush, 0, {});
  Submitted read = Submit(kIn, 0, {Buf(kData)});
  Submitted write = Submit(kOut, 0, {Buf(kData + (2 * kSector))});
  kick_at_start_ = [this] { ASSERT_THAT(Kick(), IsOk()); };
  Idle();
  ASSERT_EQ(driver_.calls.size(), 3);
  EXPECT_EQ(driver_.calls[0].now, kKickTime + kLatencies.read_ns);
  EXPECT_EQ(driver_.calls[1].now, kKickTime + kLatencies.write_ns);
  EXPECT_EQ(driver_.calls[2].now, kKickTime + kLatencies.flush_ns);
  EXPECT_THAT(std::vector({Used(0).first, Used(1).first, Used(2).first}),
              ElementsAre(read.head, write.head, flush.head));
  EXPECT_EQ(wire_.to_guest.back(),
            (TimeTravelMessage{
                .op = TimeTravelOp::kRun, .seq = kRunSeq, .time = kIdleUntil}));
}

TEST_F(DeviceTest, RequestsDueAtTheSameTimeCompleteInSubmissionOrder) {
  Handshake();
  Submitted first = Submit(kIn, 0, {Buf(kData)});
  Submitted second = Submit(kIn, 1, {Buf(kData + (2 * kSector))});
  kick_at_start_ = [this] { ASSERT_THAT(Kick(), IsOk()); };
  Idle();
  EXPECT_EQ(Used(0).first, first.head);
  EXPECT_EQ(Used(1).first, second.head);
  ASSERT_EQ(driver_.calls.size(), 2);
  EXPECT_EQ(driver_.calls[0].now, driver_.calls[1].now);
}

// The schedule: a read (1000 ns) submitted first and a write (2000 ns) second
// complete in that order by their latencies; `order 1 before 0` reverses them.
TEST_F(DeviceTest, ARuleCompletesALaterRequestBeforeAnEarlierOne) {
  ASSERT_OK_AND_ASSIGN(RequestSchedule schedule,
                       RequestSchedule::Parse("order 1 before 0"));
  ASSERT_OK_AND_ASSIGN(
      device_, VhostUserBlk::Create(&driver_, &driver_, &image_,
                                    controller_.get(), kLatencies, &schedule));
  Handshake();
  Submitted read = Submit(kIn, 0, {Buf(kData)});
  Submitted write = Submit(kOut, 0, {Buf(kData + (2 * kSector))});
  kick_at_start_ = [this] { ASSERT_THAT(Kick(), IsOk()); };
  Idle();
  EXPECT_THAT(std::vector({Used(0).first, Used(1).first}),
              ElementsAre(write.head, read.head));
  EXPECT_THAT(schedule.Unfinished(), testing::IsEmpty());
  EXPECT_EQ(device_->RequestsInFlight(), 0);
  // The held read is not completed before the write: its call comes later.
  ASSERT_EQ(driver_.calls.size(), 2);
  EXPECT_EQ(driver_.calls[0].now, kKickTime + kLatencies.write_ns);
  // The read was due long before: it completes when the write does.
  EXPECT_EQ(driver_.calls[1].now, kKickTime + kLatencies.write_ns);
}

// A held request that is not yet due waits for its own due time as well: the
// write (2000 ns) was held for the read (1000 ns) and still takes 2000 ns.
TEST_F(DeviceTest, AHeldRequestNotYetDueCompletesAtItsOwnDueTime) {
  ASSERT_OK_AND_ASSIGN(RequestSchedule schedule,
                       RequestSchedule::Parse("order 0 before 1"));
  ASSERT_OK_AND_ASSIGN(
      device_, VhostUserBlk::Create(&driver_, &driver_, &image_,
                                    controller_.get(), kLatencies, &schedule));
  Handshake();
  Submitted read = Submit(kIn, 0, {Buf(kData)});
  Submitted write = Submit(kOut, 0, {Buf(kData + (2 * kSector))});
  kick_at_start_ = [this] { ASSERT_THAT(Kick(), IsOk()); };
  Idle();
  EXPECT_THAT(std::vector({Used(0).first, Used(1).first}),
              ElementsAre(read.head, write.head));
  ASSERT_EQ(driver_.calls.size(), 2);
  EXPECT_EQ(driver_.calls[0].now, kKickTime + kLatencies.read_ns);
  EXPECT_EQ(driver_.calls[1].now, kKickTime + kLatencies.write_ns);
}

// A rule for requests the guest never makes changes nothing.
TEST_F(DeviceTest, ARuleOfOtherRequestsKeepsTheLatencyOrder) {
  ASSERT_OK_AND_ASSIGN(RequestSchedule schedule,
                       RequestSchedule::Parse("order 7 before 8"));
  ASSERT_OK_AND_ASSIGN(
      device_, VhostUserBlk::Create(&driver_, &driver_, &image_,
                                    controller_.get(), kLatencies, &schedule));
  Handshake();
  Submitted read = Submit(kIn, 0, {Buf(kData)});
  Submitted write = Submit(kOut, 0, {Buf(kData + (2 * kSector))});
  kick_at_start_ = [this] { ASSERT_THAT(Kick(), IsOk()); };
  Idle();
  EXPECT_THAT(std::vector({Used(0).first, Used(1).first}),
              ElementsAre(read.head, write.head));
}

// A rule by kind: the write (2000 ns) is submitted first and the flush (5000
// ns) after it, which completes later; `order disk 0 flush 0 before disk 0
// write 0` has the flush complete first.
TEST_F(DeviceTest, AFlushCompletesBeforeAnEarlierWriteByKind) {
  ASSERT_OK_AND_ASSIGN(
      RequestSchedule schedule,
      RequestSchedule::Parse("order disk 0 flush 0 before disk 0 write 0"));
  ASSERT_OK_AND_ASSIGN(
      device_, VhostUserBlk::Create(&driver_, &driver_, &image_,
                                    controller_.get(), kLatencies, &schedule));
  Handshake();
  Submitted write = Submit(kOut, 0, {Buf(kData)});
  Submitted flush = Submit(kFlush, 0, {});
  kick_at_start_ = [this] { ASSERT_THAT(Kick(), IsOk()); };
  Idle();
  EXPECT_THAT(std::vector({Used(0).first, Used(1).first}),
              ElementsAre(flush.head, write.head));
  EXPECT_THAT(schedule.Unfinished(), testing::IsEmpty());
  ASSERT_EQ(driver_.calls.size(), 2);
  EXPECT_EQ(driver_.calls[0].now, kKickTime + kLatencies.flush_ns);
}

// Two writes of one commit complete in reverse order; a read between them
// does not shift the count, which a global number would.
TEST_F(DeviceTest, TheSecondWriteCompletesBeforeTheFirstByKind) {
  ASSERT_OK_AND_ASSIGN(
      RequestSchedule schedule,
      RequestSchedule::Parse("order disk 0 write 1 before disk 0 write 0"));
  ASSERT_OK_AND_ASSIGN(
      device_, VhostUserBlk::Create(&driver_, &driver_, &image_,
                                    controller_.get(), kLatencies, &schedule));
  Handshake();
  Submitted first = Submit(kOut, 0, {Buf(kData)});
  Submitted read = Submit(kIn, 0, {Buf(kData + (2 * kSector))});
  Submitted second = Submit(kOut, 1, {Buf(kDataSector4)});
  kick_at_start_ = [this] { ASSERT_THAT(Kick(), IsOk()); };
  Idle();
  std::vector<std::uint32_t> expected = {read.head, second.head, first.head};
  EXPECT_EQ(UsedHeads(expected.size()), expected);
}

// GET_ID (a Debian rootfs's udev sends it), a request type the device does
// not know and a malformed chain are not reads: they do not advance the
// count `disk 0 read K` names.
TEST_F(DeviceTest, RequestsOfNoKindDoNotCountAsReads) {
  constexpr std::uint32_t kSmall = 16;
  ASSERT_OK_AND_ASSIGN(
      RequestSchedule schedule,
      RequestSchedule::Parse("order disk 0 read 1 before disk 0 read 0"));
  ASSERT_OK_AND_ASSIGN(
      device_, VhostUserBlk::Create(&driver_, &driver_, &image_,
                                    controller_.get(), kLatencies, &schedule));
  Handshake();
  // Descriptor 0 chains to itself: a malformed chain.
  SetDesc(0, kHeaders, kBlkHeaderBytes, kNext, 0);
  Publish(0);
  ++next_desc_;
  Submitted id = Submit(kGetId, 0, {Buf(kData, kIdBytes)});
  Submitted unknown = Submit(kDiscard, 0, {Buf(kData, kSmall)});
  Submitted first = Submit(kIn, 0, {Buf(kDataSector4)});
  Submitted second = Submit(kIn, 1, {Buf(kDataSector6)});
  kick_at_start_ = [this] { ASSERT_THAT(Kick(), IsOk()); };
  Idle();
  // The unsupported and malformed requests are answered at the kick, GET_ID
  // after its 10 ns, then the second read before the first by the rule.
  std::vector<std::uint32_t> expected = {0, unknown.head, id.head, second.head,
                                         first.head};
  EXPECT_EQ(UsedHeads(expected.size()), expected);
}

// A request that a rule makes wait for itself would hang the guest: the
// kick fails and says which.
TEST_F(DeviceTest, ARequestThatWaitsForItselfFailsTheKick) {
  ASSERT_OK_AND_ASSIGN(RequestSchedule schedule,
                       RequestSchedule::Parse("order 0 before disk 0 read 0"));
  ASSERT_OK_AND_ASSIGN(
      device_, VhostUserBlk::Create(&driver_, &driver_, &image_,
                                    controller_.get(), kLatencies, &schedule));
  Handshake();
  Submit(kIn, 0, {Buf(kData)});
  EXPECT_THAT(Kick(), StatusIs(absl::StatusCode::kFailedPrecondition,
                               testing::HasSubstr("waits for itself")));
}

// A rule names a disk: this device is disk 1, so a rule of disk 0 holds
// nothing, and the rule of disk 1 does.
TEST_F(DeviceTest, ARuleByKindAppliesOnlyToItsOwnDisk) {
  ASSERT_OK_AND_ASSIGN(
      RequestSchedule schedule,
      RequestSchedule::Parse("order disk 0 write 1 before disk 0 write 0;"
                             "order disk 1 read 1 before disk 1 read 0"));
  constexpr std::size_t kSecondDisk = 1;
  ASSERT_OK_AND_ASSIGN(
      device_,
      VhostUserBlk::Create(&driver_, &driver_, &image_, controller_.get(),
                           kLatencies, &schedule, kSecondDisk));
  Handshake();
  Submitted write = Submit(kOut, 0, {Buf(kData)});
  Submitted other_write = Submit(kOut, 1, {Buf(kData + (2 * kSector))});
  Submitted read = Submit(kIn, 0, {Buf(kDataSector4)});
  Submitted other_read = Submit(kIn, 1, {Buf(kDataSector6)});
  kick_at_start_ = [this] { ASSERT_THAT(Kick(), IsOk()); };
  Idle();
  std::vector<std::uint32_t> expected = {other_read.head, read.head, write.head,
                                         other_write.head};
  EXPECT_EQ(UsedHeads(expected.size()), expected);
}

// A rule whose first request never comes cannot hold: the held request stays
// in flight, so the guest ending is a loss of I/O, and the schedule says why.
TEST_F(DeviceTest, ARuleWhoseFirstRequestNeverComesLeavesTheRequestInFlight) {
  ASSERT_OK_AND_ASSIGN(RequestSchedule schedule,
                       RequestSchedule::Parse("order 5 before 0"));
  ASSERT_OK_AND_ASSIGN(
      device_, VhostUserBlk::Create(&driver_, &driver_, &image_,
                                    controller_.get(), kLatencies, &schedule));
  Handshake();
  Submit(kIn, 0, {Buf(kData)});
  kick_at_start_ = [this] { ASSERT_THAT(Kick(), IsOk()); };
  Idle();
  EXPECT_EQ(UsedIdx(), 0);
  EXPECT_EQ(device_->RequestsInFlight(), 1);
  EXPECT_TRUE(device_->IoInFlight());
  EXPECT_THAT(schedule.Unfinished(),
              ElementsAre(testing::HasSubstr("request 0 waits for request 5")));
}

TEST_F(DeviceTest, ACallHoldsTheRunUntilTheGuestsReplyAndCarriesQueue0) {
  Handshake();
  Submit(kFlush, 0, {});
  kick_at_start_ = [this] { ASSERT_THAT(Kick(), IsOk()); };
  before_reply_ = [this] {
    for (const TimeTravelMessage &sent : wire_.to_guest) {
      EXPECT_NE(sent.op, TimeTravelOp::kRun);
    }
    ++replies_checked_;
  };
  Idle();
  EXPECT_EQ(replies_checked_, 1);
  ASSERT_EQ(driver_.calls.size(), 1);
  const VhostUserMessage &call = driver_.calls[0].message;
  EXPECT_EQ(call.request, kSlaveVringCall);
  EXPECT_EQ(call.flags, kVersion | kNeedReply);
  EXPECT_EQ(call.payload, Builder().U32(0).U32(0).Build());
  EXPECT_EQ(wire_.to_guest.back().op, TimeTravelOp::kRun);
}

TEST_F(DeviceTest, IoIsInFlightFromTheKickUntilTheGuestsReplyToTheCall) {
  Handshake();
  Submit(kFlush, 0, {});
  EXPECT_FALSE(device_->IoInFlight());
  ASSERT_THAT(Kick(), IsOk());
  // Queued on the controller, not yet completed.
  EXPECT_TRUE(device_->IoInFlight());
  Idle();
  EXPECT_EQ(driver_.calls.size(), 1u);
  EXPECT_FALSE(device_->IoInFlight());
}

// What a killed host reports for the disk: the requests kicked and not yet
// completed on the controller.
TEST_F(DeviceTest, RequestsInFlightCountsAKickedRequestUntilItCompletes) {
  Handshake();
  Submit(kFlush, 0, {});
  EXPECT_EQ(device_->RequestsInFlight(), 0);
  ASSERT_THAT(Kick(), IsOk());
  EXPECT_EQ(device_->RequestsInFlight(), 1);
  Idle();
  EXPECT_EQ(device_->RequestsInFlight(), 0);
}

// A count, not a flag: two kicked requests are two.
TEST_F(DeviceTest, RequestsInFlightCountsEveryKickedRequest) {
  constexpr int kRequests = 2;
  Handshake();
  Submit(kFlush, 0, {});
  Submit(kFlush, 0, {});
  ASSERT_THAT(Kick(), IsOk());
  EXPECT_EQ(device_->RequestsInFlight(), kRequests);
  Idle();
  EXPECT_EQ(device_->RequestsInFlight(), 0);
}

// A request is done when Complete ran, not when the guest has answered the
// call that told it so: the report of a hang must not count a finished
// request while the controller holds the guest for that reply.
TEST_F(DeviceTest, RequestsInFlightEndsAtTheCompletionNotTheGuestsReply) {
  Handshake();
  Submit(kFlush, 0, {});
  ASSERT_THAT(Kick(), IsOk());
  before_reply_ = [this] {
    EXPECT_EQ(device_->RequestsInFlight(), 0);
    ++replies_checked_;
  };
  Idle();
  EXPECT_EQ(replies_checked_, 1);
}

// A malformed chain is answered like any other, so it counts until then.
TEST_F(DeviceTest, ARequestWithAMalformedChainCountsUntilItCompletes) {
  Handshake();
  Submit(kFlush, 0, {});
  SetDesc(0, kHeaders, kBlkHeaderBytes, 0);  // the header, with nothing after
  ASSERT_THAT(Kick(), IsOk());
  EXPECT_EQ(device_->RequestsInFlight(), 1);
  Idle();
  EXPECT_EQ(device_->RequestsInFlight(), 0);
}

TEST_F(DeviceTest, AReplyWithNoCallOutstandingIsAnError) {
  EXPECT_THAT(ReplyToCall(), StatusIs(absl::StatusCode::kFailedPrecondition));
}

TEST_F(DeviceTest, AReplyThatIsNotTheCallsIsRefused) {
  constexpr std::uint32_t kNotACall = 3;
  Handshake();
  Submit(kFlush, 0, {});
  ASSERT_THAT(Kick(), IsOk());
  before_reply_ = [this] {
    EXPECT_THAT(
        device_->HandleBackendReply({.request = kNotACall,
                                     .flags = kVersion | kReplyFlag,
                                     .payload = Builder().U64(0).Build(),
                                     .fds = {}}),
        StatusIs(absl::StatusCode::kInvalidArgument));
  };
  // The guest answers 1: it did not know the queue. The hold is still
  // released, so the guest is not left stopped by a device error.
  reply_value_ = 1;
  reply_code_ = absl::StatusCode::kInternal;
  Idle();
  EXPECT_EQ(wire_.to_guest.back().op, TimeTravelOp::kRun);
}

TEST_F(DeviceTest, ProtocolFeaturesWithoutReplyAckAreRefused) {
  // The kick's reply is what blocks the guest until the requests are queued.
  EXPECT_THAT(
      SendU64(kSetProtocolFeatures, Bit(kBitSlaveReq) | Bit(kBitInband)),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("REPLY_ACK")));
}

TEST_F(DeviceTest, AnIndirectTableOfExactlyTheQueueSizeIsServed) {
  constexpr std::uint32_t kDataEntries = kQueueSize - 2;
  constexpr std::uint64_t kPiece = 32;
  Handshake();
  std::vector<Entry> entries = IndirectEntries(0);
  entries.resize(kQueueSize);
  entries[0].next = 1;
  for (std::uint16_t i = 1; i <= kDataEntries; ++i) {
    entries[i] = {.addr = kData + (kPiece * (i - 1)),
                  .len = kPiece,
                  .flags = kNext | kWrite,
                  .next = static_cast<std::uint16_t>(i + 1)};
  }
  entries[kQueueSize - 1] = {
      .addr = kIndirectStatus, .len = 1, .flags = kWrite, .next = 0};
  PublishIndirect(entries, kQueueSize * kDescBytes, kIndirect);
  ASSERT_THAT(Kick(), IsOk());
  Idle();
  EXPECT_EQ(driver_.Peek<std::uint8_t>(kIndirectStatus), kOk);
  EXPECT_EQ(Used(0).second, (kDataEntries * kPiece) + 1);
  EXPECT_TRUE(Same(image_.Sectors(0, 1).first(kDataEntries * kPiece),
                   GuestBytes(kData, kDataEntries * kPiece)));
}

enum class IndirectFault {
  kTableWithNext,
  kZeroLength,
  kLengthNotAMultipleOfADescriptor,
  kNextOutsideTheTable,
  kNestedIndirect,
  kLoop,
  kLongerThanTheQueue,
  kHugeLength,
};

// virtio 1.x 2.7.5.3 and 2.7.5.3.1: an indirect descriptor does not chain,
// its table is whole descriptors that do not nest, and a chain is no longer
// than the queue. The guest gets an empty completion, never a hang or a crash.
class MalformedIndirectTest : public DeviceTest {
 protected:
  void Run(IndirectFault fault) {
    constexpr std::uint32_t kTableEntries = 3;
    constexpr std::uint32_t kNotAMultiple = 40;
    constexpr std::uint32_t kHugeTable = 0xFFFFFFF0;
    constexpr std::uint16_t kOutsideTable = kTableEntries;
    constexpr std::uint16_t kBackToTheStart = 0;
    constexpr std::uint64_t kPiece = 16;
    Handshake();
    std::vector<Entry> entries = IndirectEntries(0);
    std::uint32_t len = kTableEntries * kDescBytes;
    std::uint16_t flags = kIndirect;
    switch (fault) {
      case IndirectFault::kTableWithNext:
        flags |= kNext;
        break;
      case IndirectFault::kZeroLength:
        len = 0;
        break;
      case IndirectFault::kLengthNotAMultipleOfADescriptor:
        len = kNotAMultiple;
        break;
      case IndirectFault::kNextOutsideTheTable:
        entries[0].next = kOutsideTable;
        break;
      case IndirectFault::kNestedIndirect:
        entries[1].flags |= kIndirect;
        break;
      case IndirectFault::kLoop:
        entries[1].next = kBackToTheStart;
        break;
      case IndirectFault::kLongerThanTheQueue:
        entries.resize(kQueueSize + 1);
        for (std::uint16_t i = 1; i < kQueueSize; ++i) {
          entries[i] = {.addr = kData + (kPiece * i),
                        .len = kPiece,
                        .flags = kNext | kWrite,
                        .next = static_cast<std::uint16_t>(i + 1)};
        }
        entries[kQueueSize] = {
            .addr = kIndirectStatus, .len = 1, .flags = kWrite, .next = 0};
        len = (kQueueSize + 1) * kDescBytes;
        break;
      case IndirectFault::kHugeLength:
        // Each step would find the loop again, 2^28 times.
        entries[0].next = kBackToTheStart;
        len = kHugeTable;
        break;
    }
    PublishIndirect(entries, len, flags);
    ASSERT_THAT(Kick(), IsOk());
    Idle();
    EXPECT_EQ(UsedIdx(), 1);
    EXPECT_EQ(Used(0), std::make_pair(std::uint32_t{0}, 0u));
    EXPECT_EQ(driver_.Peek<std::uint8_t>(kIndirectStatus), kUnwritten);
  }
};

TEST_F(MalformedIndirectTest, TableWithNext) {
  Run(IndirectFault::kTableWithNext);
}
TEST_F(MalformedIndirectTest, ZeroLength) { Run(IndirectFault::kZeroLength); }
TEST_F(MalformedIndirectTest, LengthNotAMultipleOfADescriptor) {
  Run(IndirectFault::kLengthNotAMultipleOfADescriptor);
}
TEST_F(MalformedIndirectTest, NextOutsideTheTable) {
  Run(IndirectFault::kNextOutsideTheTable);
}
TEST_F(MalformedIndirectTest, NestedIndirect) {
  Run(IndirectFault::kNestedIndirect);
}
TEST_F(MalformedIndirectTest, Loop) { Run(IndirectFault::kLoop); }
TEST_F(MalformedIndirectTest, LongerThanTheQueue) {
  Run(IndirectFault::kLongerThanTheQueue);
}
TEST_F(MalformedIndirectTest, HugeLength) { Run(IndirectFault::kHugeLength); }

// The queue size counts the direct descriptors before an indirect one: a
// direct header, then an indirect descriptor for data and status.
class DirectThenIndirectTest : public DeviceTest {
 protected:
  void Run(std::uint32_t table_entries) {
    constexpr std::uint64_t kPiece = 16;
    Handshake();
    std::vector<Entry> entries = IndirectEntries(0);
    entries.resize(table_entries);
    for (std::uint32_t i = 0; i + 1 < table_entries; ++i) {
      entries[i] = {.addr = kData + (kPiece * i),
                    .len = kPiece,
                    .flags = kNext | kWrite,
                    .next = static_cast<std::uint16_t>(i + 1)};
    }
    entries[table_entries - 1] = {
        .addr = kIndirectStatus, .len = 1, .flags = kWrite, .next = 0};
    PublishIndirect(entries, table_entries * kDescBytes, kIndirect);
    // Descriptor 0 becomes the direct header, chained to the table's.
    SetDesc(0, kHeaders, kBlkHeaderBytes, kNext, 1);
    SetDesc(1, kIndirectTable, table_entries * kDescBytes, kIndirect);
    ASSERT_THAT(Kick(), IsOk());
    Idle();
  }
};

TEST_F(DirectThenIndirectTest, ATableOfTheQueueSizeIsOneTooMany) {
  Run(kQueueSize);
  EXPECT_EQ(Used(0), std::make_pair(std::uint32_t{0}, 0u));
  EXPECT_EQ(driver_.Peek<std::uint8_t>(kIndirectStatus), kUnwritten);
}

TEST_F(DirectThenIndirectTest, ATableOfOneLessIsServed) {
  constexpr std::uint32_t kPiece = 16;
  Run(kQueueSize - 1);
  EXPECT_EQ(driver_.Peek<std::uint8_t>(kIndirectStatus), kOk);
  EXPECT_EQ(Used(0).second, ((kQueueSize - 2) * kPiece) + 1);
}

enum class ChainFault {
  kHeaderOnly,
  kStatusReadOnly,
  kStatusTwoBytes,
  kHeaderWritable,
  kHeaderShort,
};

// virtio 1.x 5.2.6: a request is a readable header of 16 bytes, data, and a
// writable status byte. A chain with no usable status byte is completed empty
// (status untouched, used length 0); one with a bad header is answered IOERR.
class MalformedChainTest : public DeviceTest {
 protected:
  void Run(ChainFault fault, std::uint8_t want_status,
           std::uint32_t want_used_len) {
    Handshake();
    Submitted s = Submit(kFlush, 0, {});  // descriptors 0 (header) and 1
    switch (fault) {
      case ChainFault::kHeaderOnly:
        SetDesc(0, kHeaders, kBlkHeaderBytes, 0);
        break;
      case ChainFault::kStatusReadOnly:
        SetDesc(1, s.status_addr, 1, 0);
        break;
      case ChainFault::kStatusTwoBytes:
        SetDesc(1, s.status_addr, 2, kWrite);
        break;
      case ChainFault::kHeaderWritable:
        SetDesc(0, kHeaders, kBlkHeaderBytes, kNext | kWrite, 1);
        break;
      case ChainFault::kHeaderShort:
        SetDesc(0, kHeaders, kBlkHeaderBytes - 1, kNext, 1);
        break;
    }
    ASSERT_THAT(Kick(), IsOk());
    Idle();
    EXPECT_EQ(Status(s), want_status);
    EXPECT_EQ(Used(0), std::make_pair(std::uint32_t{0}, want_used_len));
    EXPECT_EQ(image_.flushes, 0);
  }
};

TEST_F(MalformedChainTest, HeaderOnly) {
  Run(ChainFault::kHeaderOnly, kUnwritten, 0);
}
TEST_F(MalformedChainTest, StatusReadOnly) {
  Run(ChainFault::kStatusReadOnly, kUnwritten, 0);
}
TEST_F(MalformedChainTest, StatusTwoBytes) {
  Run(ChainFault::kStatusTwoBytes, kUnwritten, 0);
}
TEST_F(MalformedChainTest, HeaderWritable) {
  Run(ChainFault::kHeaderWritable, kIoErr, 1);
}
TEST_F(MalformedChainTest, HeaderShort) {
  Run(ChainFault::kHeaderShort, kIoErr, 1);
}

enum class IdFault { kTwoBuffers, kReadOnlyBuffer, kOutsideMemory, kShort };

// GET_ID wants exactly one writable buffer and fills as much of it as fits.
class GetIdTest : public DeviceTest {
 protected:
  void Run(IdFault fault) {
    constexpr std::uint32_t kShortBuffer = 8;
    Handshake();
    std::vector<Seg> buffers = {Buf(kData, kIdBytes)};
    if (fault == IdFault::kTwoBuffers) {
      buffers.push_back(Buf(kData + kSector, kIdBytes));
    }
    if (fault == IdFault::kOutsideMemory) {
      buffers = {Buf(kNowhere, kIdBytes)};
    }
    if (fault == IdFault::kShort) buffers = {Buf(kData, kShortBuffer)};
    Submitted g = Submit(kGetId, 0, buffers);
    if (fault == IdFault::kReadOnlyBuffer) {
      SetDesc(g.head + 1, kData, kIdBytes, kNext, g.head + 2);
    }
    ASSERT_THAT(Kick(), IsOk());
    Idle();
    if (fault == IdFault::kShort) {
      EXPECT_EQ(Status(g), kOk);
      EXPECT_EQ(Used(0).second, kShortBuffer + 1);
      EXPECT_EQ(std::string(reinterpret_cast<const char *>(
                                GuestBytes(kData, kShortBuffer).data()),
                            kShortBuffer),
                std::string("dcfs-vhost-blk").substr(0, kShortBuffer));
    } else {
      EXPECT_EQ(Status(g), kIoErr);
      EXPECT_EQ(Used(0).second, 1u);
    }
  }
};

TEST_F(GetIdTest, TwoBuffers) { Run(IdFault::kTwoBuffers); }
TEST_F(GetIdTest, ReadOnlyBuffer) { Run(IdFault::kReadOnlyBuffer); }
TEST_F(GetIdTest, OutsideMemory) { Run(IdFault::kOutsideMemory); }
TEST_F(GetIdTest, ShortBuffer) { Run(IdFault::kShort); }

TEST_F(DeviceTest, AFailedFlushGetsIoErr) {
  Handshake();
  image_.fail_flush = true;
  Submitted f = Submit(kFlush, 0, {});
  ASSERT_THAT(Kick(), IsOk());
  Idle();
  EXPECT_EQ(Status(f), kIoErr);
  EXPECT_EQ(image_.flushes, 1);
}

TEST_F(DeviceTest, AnAvailIndexMoreThanAQueueAheadIsAProtocolError) {
  Handshake();
  driver_.Poke<std::uint16_t>(kAvail + kRingIdxAt, kQueueSize + 1);
  EXPECT_THAT(Kick(), StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST_F(DeviceTest, RingIndexesWrapAtThe16BitLimitAndTheQueueSize) {
  constexpr std::uint16_t kBase = 0xFFF6;
  constexpr std::uint32_t kRequests = 20;
  constexpr std::uint16_t kDescsPerFlush = 2;
  constexpr std::uint16_t kDescSlots = 4;
  constexpr std::uint32_t kStillIntact = kQueueSize;
  Handshake();
  ASSERT_THAT(SendState(kSetVringBase, 0, kBase), IsOk());
  driver_.Poke<std::uint16_t>(kAvail + kRingIdxAt, kBase);
  auto submit = [this](std::uint32_t k) {
    next_desc_ = static_cast<std::uint16_t>((k % kDescSlots) * kDescsPerFlush);
    Submit(kFlush, 0, {});
    ASSERT_THAT(Kick(), IsOk());
  };
  submit(0);
  // The next request goes in when the guest takes the last one's completion,
  // reusing its descriptors.
  before_reply_ = [this, submit] {
    if (++submitted_ < kRequests) submit(submitted_);
  };
  Idle();
  EXPECT_EQ(driver_.calls.size(), kRequests);
  EXPECT_EQ(UsedIdx(), static_cast<std::uint16_t>(kBase + kRequests));
  // The entries of the last queue-full are the ones still in the ring.
  for (std::uint32_t k = kRequests - kStillIntact; k < kRequests; ++k) {
    std::uint64_t slot = static_cast<std::uint16_t>(kBase + k) % kQueueSize;
    EXPECT_EQ(Used(slot).first, (k % kDescSlots) * kDescsPerFlush) << k;
  }
  ASSERT_THAT(Get(kGetVringBase, Builder().U32(0).U32(0).Build()), IsOk());
  EXPECT_EQ(Load<std::uint32_t>(driver_.replies.back().payload, kConfigPiece),
            static_cast<std::uint16_t>(kBase + kRequests));
}

TEST_F(DeviceTest, SettingTheRingBaseSetsTheUsedIndexToo) {
  constexpr std::uint16_t kBase = 5;
  Handshake();
  ASSERT_THAT(SendState(kSetVringBase, 0, kBase), IsOk());
  driver_.Poke<std::uint16_t>(kAvail + kRingIdxAt, kBase);
  Submitted f = Submit(kFlush, 0, {});
  ASSERT_THAT(Kick(), IsOk());
  Idle();
  EXPECT_EQ(UsedIdx(), kBase + 1);
  EXPECT_EQ(Used(kBase).first, f.head);
}

TEST_F(DeviceTest, ADisabledRingRefusesAKick) {
  Handshake();
  Submit(kFlush, 0, {});
  ASSERT_THAT(SendState(kSetVringEnable, 0, 0), IsOk());
  EXPECT_THAT(Kick(), StatusIs(absl::StatusCode::kFailedPrecondition));
}

TEST_F(DeviceTest, TheIoHappensAtTheCompletionNotAtTheKick) {
  constexpr std::uint64_t kWriteSector = 6;
  constexpr std::uint64_t kReadSector = 7;
  constexpr std::uint8_t kFill = 0x5a;
  Handshake();
  for (std::uint64_t i = 0; i < kSector; ++i) {
    driver_.Poke<std::uint8_t>(kData + i, kFill);
  }
  std::uint64_t read_at = kData + (2 * kSector);
  Submit(kOut, kWriteSector, {Buf(kData)});
  Submit(kIn, kReadSector, {Buf(read_at)});
  ASSERT_THAT(Kick(), IsOk());
  EXPECT_EQ(image_.writes, 0);
  EXPECT_TRUE(
      std::ranges::all_of(GuestBytes(read_at, kSector),
                          [](std::byte b) { return b == std::byte{0}; }));
  Idle();
  EXPECT_EQ(image_.writes, 1);
  EXPECT_TRUE(
      Same(image_.Sectors(kReadSector, 1), GuestBytes(read_at, kSector)));
}

TEST_F(DeviceTest, MalformedAndUnknownRequestsCompleteAtTheKickTime) {
  constexpr std::uint32_t kSmall = 16;
  Handshake();
  Submitted unknown = Submit(kDiscard, 0, {Buf(kData, kSmall)});
  std::uint16_t loop = next_desc_++;
  constexpr std::uint16_t kChained = kNext;
  SetDesc(loop, kHeaders, kBlkHeaderBytes, kChained, loop);
  Publish(loop);
  Submitted flush = Submit(kFlush, 0, {});
  kick_at_start_ = [this] { ASSERT_THAT(Kick(), IsOk()); };
  Idle();
  ASSERT_EQ(driver_.calls.size(), 3);
  EXPECT_EQ(driver_.calls[0].now, kKickTime);
  EXPECT_EQ(driver_.calls[1].now, kKickTime);
  EXPECT_EQ(driver_.calls[2].now, kKickTime + kLatencies.flush_ns);
  EXPECT_THAT(std::vector({Used(0).first, Used(1).first, Used(2).first}),
              ElementsAre(unknown.head, loop, flush.head));
}

TEST_F(DeviceTest, ARegionsMmapOffsetIsWhereItsBytesStartInTheFile) {
  constexpr std::uint64_t kShift = 0x100;
  constexpr std::uint64_t kInRegion = 16;
  Handshake(kShift);
  Submitted r = Submit(kIn, 1, {Buf(kSecond + kInRegion)});
  ASSERT_THAT(Kick(), IsOk());
  Idle();
  EXPECT_EQ(Status(r), kOk);
  EXPECT_TRUE(
      Same(image_.Sectors(1, 1), GuestBytes(kSecond + kInRegion, kSector)));
  // Not where an offset of 0 would have put them.
  EXPECT_FALSE(Same(image_.Sectors(1, 1),
                    std::span(driver_.second).subspan(kInRegion, kSector)));
}

TEST_F(DeviceTest, ARingWithAvailOrUsedOutsideTheGuestsMemoryIsRefused) {
  Handshake();
  EXPECT_THAT(SetVringAddress(kDesc, kNowhere),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(SetVringAddress(kDesc, kAvail, kNowhere),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

struct Refusal {
  std::string_view name;
  std::uint32_t request;
  Bytes payload;
  std::vector<int> fds;
  absl::StatusCode code;
};

TEST_F(DeviceTest, MalformedMessagesAreRefusedWithTheirCause) {
  constexpr int kUnmappableFd = 99;
  constexpr std::uint32_t kTooManyRegions = 9;
  constexpr std::size_t kShortPayload = 4;
  constexpr std::size_t kRegionBytes = 32;
  constexpr std::uint32_t kOtherQueue = 1;
  std::vector<Refusal> refusals = {
      {.name = "slave request fd missing",
       .request = kSetSlaveReqFd,
       .payload = {},
       .fds = {},
       .code = absl::StatusCode::kInvalidArgument},
      {.name = "two slave request fds",
       .request = kSetSlaveReqFd,
       .payload = {},
       .fds = {kRequestFd, kFd},
       .code = absl::StatusCode::kInvalidArgument},
      {.name = "short features payload",
       .request = kSetFeatures,
       .payload = Builder().Zeros(kShortPayload).Build(),
       .fds = {},
       .code = absl::StatusCode::kInvalidArgument},
      {.name = "short vring state payload",
       .request = kSetVringBase,
       .payload = Builder().Zeros(kShortPayload).Build(),
       .fds = {},
       .code = absl::StatusCode::kInvalidArgument},
      {.name = "short kick payload",
       .request = kVringKick,
       .payload = Builder().Zeros(kShortPayload).Build(),
       .fds = {},
       .code = absl::StatusCode::kInvalidArgument},
      {.name = "mem table shorter than its header",
       .request = kSetMemTable,
       .payload = Builder().Zeros(kShortPayload).Build(),
       .fds = {},
       .code = absl::StatusCode::kInvalidArgument},
      {.name = "too many regions",
       .request = kSetMemTable,
       .payload = Builder()
                      .U32(kTooManyRegions)
                      .U32(0)
                      .Zeros(kTooManyRegions * kRegionBytes)
                      .Build(),
       .fds = {},
       .code = absl::StatusCode::kInvalidArgument},
      {.name = "mem table size disagrees with its count",
       .request = kSetMemTable,
       .payload = Builder().U32(1).U32(0).Zeros(2 * kRegionBytes).Build(),
       .fds = {kFd},
       .code = absl::StatusCode::kInvalidArgument},
      {.name = "region fd the memory cannot map",
       .request = kSetMemTable,
       .payload = Builder().U32(1).U32(0).Zeros(kRegionBytes).Build(),
       .fds = {kUnmappableFd},
       .code = absl::StatusCode::kNotFound},
      {.name = "vring address of the wrong size",
       .request = kSetVringAddr,
       .payload = Builder().Zeros(kShortPayload).Build(),
       .fds = {},
       .code = absl::StatusCode::kInvalidArgument},
      {.name = "vring address of another queue",
       .request = kSetVringAddr,
       .payload = Builder()
                      .U32(kOtherQueue)
                      .U32(0)
                      .U64(kDesc)
                      .U64(kUsed)
                      .U64(kAvail)
                      .U64(0)
                      .Build(),
       .fds = {},
       .code = absl::StatusCode::kInvalidArgument},
      {.name = "vring address before the queue size",
       .request = kSetVringAddr,
       .payload = Builder()
                      .U32(0)
                      .U32(0)
                      .U64(kDesc)
                      .U64(kUsed)
                      .U64(kAvail)
                      .U64(0)
                      .Build(),
       .fds = {},
       .code = absl::StatusCode::kFailedPrecondition},
      {.name = "config request shorter than its header",
       .request = kGetConfig,
       .payload = Builder().Zeros(kShortPayload).Build(),
       .fds = {},
       .code = absl::StatusCode::kInvalidArgument},
  };
  for (const Refusal &refusal : refusals) {
    SCOPED_TRACE(refusal.name);
    EXPECT_THAT(Send(refusal.request, refusal.payload, refusal.fds),
                StatusIs(refusal.code));
  }
}

}  // namespace
}  // namespace dcfs
