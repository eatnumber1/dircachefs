// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of the combined link (row F1540, step 7a): the real controller
// and vhost-user-blk device behind real sockets, with a peer written here
// that plays the guest. No UML, no sleeps: every wait is on a socket the
// peer controls. A test that runs the controller on a thread has the thread
// shut its sockets down when Run() ends, so a failure shows as an end of
// stream on the peer and not as a wait for the Bazel timeout.
#include "test/qemu/combined_link.h"

#include <poll.h>
#include <sys/poll.h>
#include <sys/socket.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <thread>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/link_test_wire.h"
#include "test/qemu/socket_io.h"
#include "test/qemu/time_travel_controller.h"
#include "test/qemu/time_travel_message.h"
#include "test/qemu/unix_time_travel_link.h"
#include "test/qemu/unix_vhost_user_link.h"
#include "test/qemu/vhost_user_blk.h"
#include "test/qemu/vhost_user_blk_io.h"
#include "test/qemu/vhost_user_blk_wire.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;

using Pair = std::pair<FileDescriptor, FileDescriptor>;

constexpr std::uint32_t kSomeSeq = 4;
constexpr std::uint32_t kSetOwner = 3;
constexpr std::uint32_t kUnknownRequest = 99;
constexpr std::uint32_t kNeedReply = 8;
constexpr std::uint64_t Bit(int number) { return std::uint64_t{1} << number; }
// Protocol feature bits (vhost_user.h).
constexpr int kBitReplyAck = 3;
constexpr int kBitSlaveReq = 5;
constexpr int kBitConfig = 9;
constexpr int kBitInband = 14;
constexpr std::uint64_t kProtocolFeatures =
    Bit(kBitReplyAck) | Bit(kBitSlaveReq) | Bit(kBitConfig) | Bit(kBitInband);

constexpr std::size_t kHeaderBytes = 12;
constexpr std::size_t kMessageBytes = 16;
// The START ACK's descriptors: the memfd and the log fd.
constexpr std::size_t kStartAckFds = 2;
constexpr std::size_t kPageBytes = 4096;
constexpr std::size_t kImageSectors = 16;
// The guest's one page of memory, at this guest address: the descriptor
// table, the avail and used rings, the request header and its status byte.
constexpr std::uint64_t kGuest = 0x100000;
constexpr std::uint64_t kDescAt = 0;
constexpr std::uint64_t kAvailAt = 0x200;
constexpr std::uint64_t kUsedAt = 0x400;
constexpr std::uint64_t kRequestAt = 0x800;
constexpr std::uint64_t kStatusAt = 0x810;
// struct vring_desc: addr, len, flags, next.
constexpr std::uint64_t kDescBytes = 16;
constexpr std::uint64_t kDescLenAt = 8;
constexpr std::uint64_t kDescFlagsAt = 12;
constexpr std::uint64_t kDescNextAt = 14;
constexpr std::uint16_t kDescNext = 1;
constexpr std::uint16_t kDescWrite = 2;
constexpr std::uint32_t kQueueSize = 16;
// virtio_blk_outhdr is 16 bytes: type, ioprio, sector.
constexpr std::uint32_t kBlkHeaderBytes = 16;
constexpr std::uint32_t kFlushType = 4;
constexpr std::uint8_t kUnwritten = 0xee;
constexpr std::uint64_t kEpoch = 1'700'000'000'000'000'000;
constexpr std::uint64_t kKickTime = 1000;
constexpr VhostUserBlkLatencies kLatencies = {
    .read_ns = 1000, .write_ns = 2000, .flush_ns = 5000, .get_id_ns = 10};
// The flush kicked at kKickTime completes, and calls the guest, at this time.
constexpr std::uint64_t kCompleteAt = kKickTime + kLatencies.flush_ns;
constexpr std::uint64_t kRequestedTime = 100'000;

template <typename T>
void Put(Bytes &page, std::uint64_t at, T value) {
  std::ranges::copy(AsBytes(value),
                    page.begin() + static_cast<std::ptrdiff_t>(at));
}

Bytes State(std::uint32_t index, std::uint32_t num) {
  return Concat(AsBytes(index), AsBytes(num));
}

// The guest's accepting answer to the device's SLAVE_VRING_CALL.
Bytes ReplyToTheCall() {
  return VhostMessage(kVhostUserSlaveVringCall,
                      kVhostUserVersion | kVhostUserFlagReply,
                      AsBytes<std::uint64_t>(0));
}

bool Readable(const FileDescriptor &fd) {
  absl::StatusOr<std::int16_t> events = syscalls::poll(fd, POLLIN, 0);
  return events.ok() && *events != 0;
}

class CombinedLinkTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(Pair time_travel,
                         syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    ASSERT_OK_AND_ASSIGN(Pair vhost_user,
                         syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    time_travel_peer_ = std::move(time_travel.second);
    vhost_user_peer_ = std::move(vhost_user.second);
    // Duplicates for the runner thread to shut down when Run() ends.
    ASSERT_OK_AND_ASSIGN(time_travel_dup_, syscalls::dup(time_travel.first));
    ASSERT_OK_AND_ASSIGN(vhost_user_dup_, syscalls::dup(vhost_user.first));
    ASSERT_OK_AND_ASSIGN(
        auto time_travel_link,
        UnixTimeTravelLink::Create(std::move(time_travel.first)));
    ASSERT_OK_AND_ASSIGN(vhost_user_link_, UnixVhostUserLink::Create(
                                               std::move(vhost_user.first)));
    ASSERT_OK_AND_ASSIGN(auto link,
                         CombinedLink::Create(std::move(time_travel_link),
                                              {vhost_user_link_.get()}));
    link_ = link.get();
    ASSERT_OK_AND_ASSIGN(controller_,
                         TimeTravelController::Create(std::move(link), kEpoch));

    ASSERT_OK_AND_ASSIGN(guest_memory_, MemfdCreate("guest", 0));
    ASSERT_THAT(BackingFtruncate(guest_memory_, kPageBytes), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor image, MemfdCreate("image", 0));
    ASSERT_THAT(BackingFtruncate(image, kImageSectors * kBlkSectorBytes),
                IsOk());
    ASSERT_OK_AND_ASSIGN(store_, FileBlockStore::Create(std::move(image)));
    ASSERT_OK_AND_ASSIGN(
        device_,
        VhostUserBlk::Create(vhost_user_link_.get(), &memory_, store_.get(),
                             controller_.get(), kLatencies));
    ASSERT_THAT(link_->SetDevice(0, device_.get()), IsOk());
  }

  void TearDown() override {
    // A guest that goes away ends Run().
    time_travel_peer_ = FileDescriptor();
    if (runner_.joinable()) runner_.join();
  }

  // Runs the controller on its own thread, which ends by shutting down every
  // socket of the links: each read of a peer then ends, and says why.
  void StartRunner() {
    runner_ = std::thread([this] {
      run_status_ = controller_->Run();
      Shutdown(time_travel_dup_, SHUT_RDWR).IgnoreError();
      Shutdown(vhost_user_dup_, SHUT_RDWR).IgnoreError();
      if (vhost_user_link_->backend() != nullptr) {
        Shutdown(*vhost_user_link_->backend(), SHUT_RDWR).IgnoreError();
      }
    });
  }

  absl::Status SendGuest(const TimeTravelMessage &message) {
    return WriteAll(time_travel_peer_, AsBytes(message));
  }
  absl::StatusOr<TimeTravelMessage> ReadHost() {
    Bytes wire(kMessageBytes);
    RETURN_IF_ERROR(ReadMessage(time_travel_peer_, wire));
    static_assert(kMessageBytes == sizeof(TimeTravelMessage));
    std::array<std::byte, sizeof(TimeTravelMessage)> raw = {};
    std::ranges::copy(wire, raw.begin());
    return std::bit_cast<TimeTravelMessage>(raw);
  }
  // The host's next message is the ACK of `seq`, with `time`.
  void ExpectAck(std::uint32_t seq, std::uint64_t time) {
    absl::StatusOr<TimeTravelMessage> message = ReadHost();
    ASSERT_THAT(message, IsOk());
    EXPECT_EQ(*message,
              (TimeTravelMessage{
                  .op = TimeTravelOp::kAck, .seq = seq, .time = time}));
  }
  absl::Status SendDevice(std::uint32_t request, const Bytes &payload = {}) {
    return WriteAll(vhost_user_peer_,
                    VhostMessage(request, kVhostUserVersion, payload));
  }
  // A message with one descriptor, as the guest sends SET_MEM_TABLE.
  absl::Status SendDeviceWithFd(std::uint32_t request, const Bytes &payload,
                                const FileDescriptor &fd) {
    std::array<const FileDescriptor *, 1> fds = {&fd};
    return syscalls::sendmsg(vhost_user_peer_,
                             VhostMessage(request, kVhostUserVersion, payload),
                             fds)
        .status();
  }

  // The guest's memory: a flush request as one chain, header then status.
  absl::Status WriteFlushRequest() {
    Bytes memory(kPageBytes);
    Put<std::uint64_t>(memory, kDescAt, kGuest + kRequestAt);
    Put<std::uint32_t>(memory, kDescAt + kDescLenAt, kBlkHeaderBytes);
    Put<std::uint16_t>(memory, kDescAt + kDescFlagsAt, kDescNext);
    Put<std::uint16_t>(memory, kDescAt + kDescNextAt, 1);
    Put<std::uint64_t>(memory, kDescAt + kDescBytes, kGuest + kStatusAt);
    Put<std::uint32_t>(memory, kDescAt + kDescBytes + kDescLenAt, 1);
    Put<std::uint16_t>(memory, kDescAt + kDescBytes + kDescFlagsAt, kDescWrite);
    // The avail ring's idx is 1, and its first entry is head 0.
    Put<std::uint16_t>(memory, kAvailAt + kRingIdxOffset, 1);
    Put<std::uint32_t>(memory, kRequestAt, kFlushType);
    Put<std::uint8_t>(memory, kStatusAt, kUnwritten);
    return BackingPwrite(guest_memory_, memory.data(), memory.size(), 0)
        .status();
  }

  // What virtio_uml sends at probe, up to enabling the ring, with a flush
  // request in the guest's memory. The device's replies, if any, are not
  // asked for (no NEED_REPLY).
  void WriteHandshake() {
    ASSERT_THAT(WriteFlushRequest(), IsOk());
    ASSERT_OK_AND_ASSIGN(Pair channel,
                         syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    backend_peer_ = std::move(channel.second);
    ASSERT_THAT(
        SendDevice(kVhostUserSetProtocolFeatures, AsBytes(kProtocolFeatures)),
        IsOk());
    ASSERT_THAT(SendDevice(kSetOwner), IsOk());
    ASSERT_THAT(SendDeviceWithFd(kVhostUserSetSlaveReqFd, {}, channel.first),
                IsOk());
    // One region: guest address, size, user address and offset into the
    // memfd.
    Bytes table = Concat(AsBytes<std::uint32_t>(1), AsBytes<std::uint32_t>(0));
    for (std::uint64_t word :
         {kGuest, std::uint64_t{kPageBytes}, kGuest, std::uint64_t{0}}) {
      table = Concat(std::move(table), AsBytes(word));
    }
    ASSERT_THAT(SendDeviceWithFd(kVhostUserSetMemTable, table, guest_memory_),
                IsOk());
    ASSERT_THAT(SendDevice(kVhostUserSetVringNum, State(0, kQueueSize)),
                IsOk());
    ASSERT_THAT(SendDevice(kVhostUserSetVringBase, State(0, 0)), IsOk());
    Bytes addresses =
        Concat(AsBytes<std::uint32_t>(0), AsBytes<std::uint32_t>(0));
    for (std::uint64_t word : {kGuest + kDescAt, kGuest + kUsedAt,
                               kGuest + kAvailAt, std::uint64_t{0}}) {
      addresses = Concat(std::move(addresses), AsBytes(word));
    }
    ASSERT_THAT(SendDevice(kVhostUserSetVringAddr, addresses), IsOk());
    ASSERT_THAT(SendDevice(kVhostUserSetVringEnable, State(0, 1)), IsOk());
  }

  // The guest's side of a flush, with the controller on its thread: the
  // device is set up, the guest starts, kicks and sleeps; the device
  // completes the flush and calls the guest, and the call is read.
  void RunToTheCall() {
    StartRunner();
    ASSERT_NO_FATAL_FAILURE(WriteHandshake());
    // START, whose ACK carries two descriptors.
    ASSERT_THAT(SendGuest({.op = TimeTravelOp::kStart, .seq = 1, .time = 0}),
                IsOk());
    Bytes start_ack(kMessageBytes);
    ASSERT_OK_AND_ASSIGN(
        syscalls::ReceivedMessage ack,
        syscalls::recvmsg(time_travel_peer_, start_ack, kStartAckFds));
    ASSERT_EQ(ack.size, kMessageBytes);
    EXPECT_EQ(ack.fds.size(), kStartAckFds);
    // The guest's clock, then the kick at that time, then it sleeps.
    ASSERT_THAT(
        SendGuest({.op = TimeTravelOp::kUpdate, .seq = 2, .time = kKickTime}),
        IsOk());
    ASSERT_NO_FATAL_FAILURE(ExpectAck(2, 0));
    ASSERT_THAT(SendDevice(kVhostUserVringKick, State(0, 0)), IsOk());
    ASSERT_THAT(
        SendGuest(
            {.op = TimeTravelOp::kRequest, .seq = 3, .time = kRequestedTime}),
        IsOk());
    ASSERT_NO_FATAL_FAILURE(ExpectAck(3, 0));
    ASSERT_THAT(SendGuest({.op = TimeTravelOp::kWait, .seq = 4, .time = 0}),
                IsOk());
    ASSERT_NO_FATAL_FAILURE(ExpectAck(4, 0));

    // The device completed the flush and called the guest, which is held.
    Bytes call(kHeaderBytes + kVringStateBytes);
    ASSERT_THAT(ReadMessage(backend_peer_, call), IsOk());
    EXPECT_EQ(call, VhostMessage(kVhostUserSlaveVringCall,
                                 kVhostUserVersion | kNeedReply, State(0, 0)));
  }

  std::unique_ptr<UnixVhostUserLink> vhost_user_link_;
  CombinedLink *link_ = nullptr;
  std::unique_ptr<TimeTravelController> controller_;
  FileDescriptor guest_memory_;
  MappedGuestMemory memory_;
  std::unique_ptr<FileBlockStore> store_;
  std::unique_ptr<VhostUserBlk> device_;
  FileDescriptor time_travel_peer_;
  FileDescriptor vhost_user_peer_;
  FileDescriptor backend_peer_;
  FileDescriptor time_travel_dup_;
  FileDescriptor vhost_user_dup_;
  std::thread runner_;
  absl::Status run_status_;
};

TEST(CombinedLinkCreateTest, RefusesANullLink) {
  EXPECT_THAT(CombinedLink::Create(nullptr, {nullptr}).status(),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST_F(CombinedLinkTest, ADeviceMessageBeforeATimeTravelMessageIsHandledFirst) {
  ASSERT_THAT(SendDevice(kVhostUserGetFeatures), IsOk());
  TimeTravelMessage request = {
      .op = TimeTravelOp::kRequest, .seq = kSomeSeq, .time = kKickTime};
  ASSERT_THAT(SendGuest(request), IsOk());

  ASSERT_OK_AND_ASSIGN(TimeTravelMessage received, link_->Receive());
  EXPECT_EQ(received, request);
  // The device had answered by the time Receive returned.
  ASSERT_TRUE(Readable(vhost_user_peer_));
  Bytes reply(kHeaderBytes + kIntegerPayloadBytes);
  ASSERT_THAT(ReadMessage(vhost_user_peer_, reply), IsOk());
  EXPECT_EQ(Bytes(reply.begin(), reply.begin() + sizeof(std::uint32_t)),
            AsBytes(kVhostUserGetFeatures));
  EXPECT_FALSE(Readable(vhost_user_peer_));
}

TEST_F(CombinedLinkTest, ADeviceHandlersErrorIsReturnedFromReceive) {
  ASSERT_THAT(SendDevice(kUnknownRequest), IsOk());
  ASSERT_THAT(SendGuest({.op = TimeTravelOp::kRequest, .seq = 1, .time = 0}),
              IsOk());
  EXPECT_THAT(link_->Receive().status(),
              StatusIs(absl::StatusCode::kUnimplemented));
}

TEST_F(CombinedLinkTest, ADeviceMessageWithNoDeviceIsAnError) {
  ASSERT_THAT(link_->SetDevice(0, nullptr), IsOk());
  ASSERT_THAT(SendDevice(kVhostUserGetFeatures), IsOk());
  EXPECT_THAT(link_->Receive().status(),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

TEST_F(CombinedLinkTest, TheGuestClosingTheDeviceSocketWhenIdleEndsNoRun) {
  vhost_user_peer_ = FileDescriptor();
  TimeTravelMessage update = {
      .op = TimeTravelOp::kUpdate, .seq = 2, .time = kKickTime};
  ASSERT_THAT(SendGuest(update), IsOk());
  ASSERT_OK_AND_ASSIGN(TimeTravelMessage received, link_->Receive());
  EXPECT_EQ(received, update);
  // The time-travel socket is what ends the run, and with no I/O in flight
  // that is the clean end.
  time_travel_peer_ = FileDescriptor();
  EXPECT_THAT(link_->Receive().status(),
              StatusIs(absl::StatusCode::kOutOfRange));
}

// Before SetDevice there is no device to have I/O in flight.
TEST_F(CombinedLinkTest, TheTimeTravelSocketClosingWithNoDeviceIsTheCleanEnd) {
  ASSERT_THAT(link_->SetDevice(0, nullptr), IsOk());
  time_travel_peer_ = FileDescriptor();
  EXPECT_THAT(link_->Receive().status(),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST_F(CombinedLinkTest, TheGuestClosingTheBackendChannelWhenIdleEndsNoRun) {
  ASSERT_NO_FATAL_FAILURE(WriteHandshake());
  backend_peer_ = FileDescriptor();
  TimeTravelMessage update = {
      .op = TimeTravelOp::kUpdate, .seq = 2, .time = kKickTime};
  ASSERT_THAT(SendGuest(update), IsOk());
  ASSERT_OK_AND_ASSIGN(TimeTravelMessage received, link_->Receive());
  EXPECT_EQ(received, update);
  // The closed channel is no longer polled, so a second message is returned.
  ASSERT_THAT(SendGuest(update), IsOk());
  ASSERT_OK_AND_ASSIGN(received, link_->Receive());
  EXPECT_EQ(received, update);
}

// A flush kicked and queued on the controller, which has not completed.
TEST_F(CombinedLinkTest, ADeviceSocketClosingWithIoQueuedIsDataLoss) {
  ASSERT_NO_FATAL_FAILURE(WriteHandshake());
  ASSERT_THAT(SendDevice(kVhostUserVringKick, State(0, 0)), IsOk());
  vhost_user_peer_ = FileDescriptor();
  ASSERT_THAT(SendGuest({.op = TimeTravelOp::kUpdate, .seq = 2, .time = 0}),
              IsOk());
  EXPECT_THAT(link_->Receive().status(),
              StatusIs(absl::StatusCode::kDataLoss,
                       testing::HasSubstr("I/O in flight")));
}

TEST_F(CombinedLinkTest, TheTimeTravelSocketClosingWithIoQueuedIsDataLoss) {
  ASSERT_NO_FATAL_FAILURE(WriteHandshake());
  ASSERT_THAT(SendDevice(kVhostUserVringKick, State(0, 0)), IsOk());
  time_travel_peer_ = FileDescriptor();
  EXPECT_THAT(link_->Receive().status(),
              StatusIs(absl::StatusCode::kDataLoss,
                       testing::HasSubstr("I/O in flight")));
}

// A reply with no call outstanding, as the device refuses it: an error from
// the handler reaches Receive, and the device's socket was served first.
TEST_F(CombinedLinkTest, ABackendReplyNobodyAskedForIsReturnedFromReceive) {
  ASSERT_NO_FATAL_FAILURE(WriteHandshake());
  ASSERT_THAT(WriteAll(backend_peer_, ReplyToTheCall()), IsOk());
  ASSERT_THAT(SendGuest({.op = TimeTravelOp::kUpdate, .seq = 2, .time = 0}),
              IsOk());
  EXPECT_THAT(link_->Receive().status(),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

TEST_F(CombinedLinkTest, ABackendMessageCutShortIsReturnedFromReceive) {
  ASSERT_NO_FATAL_FAILURE(WriteHandshake());
  ASSERT_THAT(WriteAll(backend_peer_, Bytes(kHeaderBytes - 1)), IsOk());
  backend_peer_ = FileDescriptor();
  ASSERT_THAT(SendGuest({.op = TimeTravelOp::kUpdate, .seq = 2, .time = 0}),
              IsOk());
  EXPECT_THAT(link_->Receive().status(), StatusIs(absl::StatusCode::kDataLoss));
}

TEST_F(CombinedLinkTest, TheMainSocketIsServedBeforeTheBackendChannel) {
  ASSERT_NO_FATAL_FAILURE(WriteHandshake());
  ASSERT_THAT(SendDevice(kVhostUserGetFeatures), IsOk());
  ASSERT_THAT(WriteAll(backend_peer_, ReplyToTheCall()), IsOk());
  ASSERT_THAT(SendGuest({.op = TimeTravelOp::kUpdate, .seq = 2, .time = 0}),
              IsOk());
  // The backend reply fails, but the main socket's request was answered
  // first.
  EXPECT_THAT(link_->Receive().status(),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  EXPECT_TRUE(Readable(vhost_user_peer_));
}

// The guest's whole life of one flush, in the order virtio_uml and UML do
// it: the device is set up on the vhost-user socket, the guest starts and
// kicks, the device completes at the kick's time plus the flush latency and
// calls, and the guest runs again only after it has replied to the call.
TEST_F(CombinedLinkTest, ABackendReplyReleasesTheHeldGuest) {
  ASSERT_NO_FATAL_FAILURE(RunToTheCall());

  // While the call is unanswered the guest asks the time and for its next
  // turn, as time_travel_add_irq_event does; the host serves both and sends
  // no RUN (it would be read here, in place of an ACK).
  ASSERT_THAT(SendGuest({.op = TimeTravelOp::kGet, .seq = 5, .time = 0}),
              IsOk());
  ASSERT_NO_FATAL_FAILURE(ExpectAck(5, kCompleteAt));
  ASSERT_THAT(
      SendGuest({.op = TimeTravelOp::kRequest, .seq = 6, .time = kCompleteAt}),
      IsOk());
  ASSERT_NO_FATAL_FAILURE(ExpectAck(6, 0));

  // The guest takes the completion and answers: only then does it run.
  ASSERT_THAT(WriteAll(backend_peer_, ReplyToTheCall()), IsOk());
  ASSERT_OK_AND_ASSIGN(TimeTravelMessage run, ReadHost());
  EXPECT_EQ(run.op, TimeTravelOp::kRun);
  EXPECT_EQ(run.time, kCompleteAt);

  ASSERT_OK_AND_ASSIGN(Bytes after, ReadFileBytes(guest_memory_, kPageBytes));
  EXPECT_EQ(after[kStatusAt], std::byte{0});
  EXPECT_EQ(after[kUsedAt + kRingIdxOffset], std::byte{1});

  time_travel_peer_ = FileDescriptor();
  runner_.join();
  EXPECT_THAT(run_status_, StatusIs(absl::StatusCode::kOutOfRange));
}

TEST_F(CombinedLinkTest,
       TheBackendChannelClosingWithTheCallUnansweredIsDataLoss) {
  ASSERT_NO_FATAL_FAILURE(RunToTheCall());
  backend_peer_ = FileDescriptor();
  runner_.join();
  EXPECT_THAT(run_status_, StatusIs(absl::StatusCode::kDataLoss,
                                    testing::HasSubstr("I/O in flight")));
}

TEST_F(CombinedLinkTest, TheTimeTravelSocketClosingWithTheGuestHeldIsDataLoss) {
  ASSERT_NO_FATAL_FAILURE(RunToTheCall());
  time_travel_peer_ = FileDescriptor();
  runner_.join();
  EXPECT_THAT(run_status_, StatusIs(absl::StatusCode::kDataLoss,
                                    testing::HasSubstr("I/O in flight")));
}

}  // namespace
}  // namespace dcfs
