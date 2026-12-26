// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of the combined link with two disks (row F1540): each disk is
// its own listening socket, connection, backend-request channel, guest
// memory and image, and both share the one controller. A peer written here
// plays the guest. No UML, no sleeps: every wait is on a socket the peer
// controls, and a failure ends the controller thread, which shuts its
// sockets down, so the peer sees an end of stream and not a hang.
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
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/combined_link.h"
#include "test/qemu/link_test_wire.h"
#include "test/qemu/request_schedule.h"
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

constexpr std::size_t kDisks = 2;
constexpr int kBacklog = 1;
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
constexpr std::size_t kStartAckFds = 2;
constexpr std::size_t kPageBytes = 4096;
constexpr std::size_t kImageSectors = 16;
// Each disk's guest memory is one page at this guest address: the
// descriptor table, the avail and used rings, the request header and its
// status byte.
constexpr std::uint64_t kGuest = 0x100000;
constexpr std::uint64_t kDescAt = 0;
constexpr std::uint64_t kAvailAt = 0x200;
constexpr std::uint64_t kUsedAt = 0x400;
constexpr std::uint64_t kRequestAt = 0x800;
constexpr std::uint64_t kStatusAt = 0x810;
constexpr std::uint64_t kDescBytes = 16;
constexpr std::uint64_t kDescLenAt = 8;
constexpr std::uint64_t kDescFlagsAt = 12;
constexpr std::uint64_t kDescNextAt = 14;
constexpr std::uint16_t kDescNext = 1;
constexpr std::uint16_t kDescWrite = 2;
constexpr std::uint32_t kQueueSize = 16;
constexpr std::uint32_t kBlkHeaderBytes = 16;
constexpr std::uint32_t kFlushType = 4;
constexpr std::uint8_t kUnwritten = 0xee;
constexpr std::uint64_t kEpoch = 1'700'000'000'000'000'000;
constexpr std::uint64_t kKickTime = 1000;
constexpr std::uint64_t kRequestedTime = 100'000;
// The first disk is slow and the second fast, so that the second's flush
// completes first although the first was kicked first.
constexpr std::array<VhostUserBlkLatencies, kDisks> kLatencies = {
    {{.flush_ns = 5000}, {.flush_ns = 2000}}};
constexpr std::uint64_t kSlowDone = kKickTime + 5000;
constexpr std::uint64_t kFastDone = kKickTime + 2000;

template <typename T>
void Put(Bytes &page, std::uint64_t at, T value) {
  std::ranges::copy(AsBytes(value),
                    page.begin() + static_cast<std::ptrdiff_t>(at));
}

Bytes State(std::uint32_t index, std::uint32_t num) {
  return Concat(AsBytes(index), AsBytes(num));
}

Bytes ReplyToTheCall() {
  return VhostMessage(kVhostUserSlaveVringCall,
                      kVhostUserVersion | kVhostUserFlagReply,
                      AsBytes<std::uint64_t>(0));
}

bool Readable(const FileDescriptor &fd) {
  absl::StatusOr<std::int16_t> events = syscalls::poll(fd, POLLIN, 0);
  return events.ok() && *events != 0;
}

// One disk's host side, and the guest's ends of its sockets.
struct Disk {
  std::string path;
  std::unique_ptr<UnixVhostUserLink> link;
  FileDescriptor guest_memory;
  MappedGuestMemory memory;
  std::unique_ptr<FileBlockStore> store;
  std::unique_ptr<VhostUserBlk> device;
  FileDescriptor peer;
  FileDescriptor backend_peer;
};

class CombinedLinkDisksTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(Pair time_travel,
                         syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    time_travel_peer_ = std::move(time_travel.second);
    ASSERT_OK_AND_ASSIGN(time_travel_dup_, syscalls::dup(time_travel.first));
    ASSERT_OK_AND_ASSIGN(
        auto time_travel_link,
        UnixTimeTravelLink::Create(std::move(time_travel.first)));
    ASSERT_OK_AND_ASSIGN(std::string directory,
                         MakeTempDirectory("/tmp", "disks"));
    std::vector<UnixVhostUserLink *> links;
    for (std::size_t i = 0; i < kDisks; ++i) {
      disks_[i].path = absl::StrCat(directory, "/vu", i, ".sock");
      ASSERT_OK_AND_ASSIGN(FileDescriptor listener,
                           ListenUnix(disks_[i].path, kBacklog));
      ASSERT_OK_AND_ASSIGN(disks_[i].link, UnixVhostUserLink::CreateListening(
                                               std::move(listener)));
      links.push_back(disks_[i].link.get());
    }
    ASSERT_OK_AND_ASSIGN(
        auto link, CombinedLink::Create(std::move(time_travel_link), links));
    link_ = link.get();
    ASSERT_OK_AND_ASSIGN(controller_,
                         TimeTravelController::Create(std::move(link), kEpoch));
    for (std::size_t i = 0; i < kDisks; ++i) {
      ASSERT_OK_AND_ASSIGN(disks_[i].guest_memory, MemfdCreate("guest", 0));
      ASSERT_THAT(BackingFtruncate(disks_[i].guest_memory, kPageBytes), IsOk());
      ASSERT_OK_AND_ASSIGN(FileDescriptor image, MemfdCreate("image", 0));
      ASSERT_THAT(BackingFtruncate(image, kImageSectors * kBlkSectorBytes),
                  IsOk());
      ASSERT_OK_AND_ASSIGN(disks_[i].store,
                           FileBlockStore::Create(std::move(image)));
      ASSERT_OK_AND_ASSIGN(
          disks_[i].device,
          VhostUserBlk::Create(disks_[i].link.get(), &disks_[i].memory,
                               disks_[i].store.get(), controller_.get(),
                               kLatencies[i], schedule_, i));
      ASSERT_THAT(link_->SetDevice(i, disks_[i].device.get()), IsOk());
    }
  }

  void TearDown() override {
    time_travel_peer_ = FileDescriptor();
    if (runner_.joinable()) runner_.join();
  }

  // Runs the controller on its own thread, which ends by shutting down every
  // socket it has: each read of a peer then ends, and says why.
  void StartRunner() {
    runner_ = std::thread([this] {
      run_status_ = controller_->Run();
      Shutdown(time_travel_dup_, SHUT_RDWR).IgnoreError();
      for (Disk &disk : disks_) {
        if (disk.link->connected()) {
          Shutdown(disk.link->connection(), SHUT_RDWR).IgnoreError();
        }
        if (disk.link->backend() != nullptr) {
          Shutdown(*disk.link->backend(), SHUT_RDWR).IgnoreError();
        }
      }
    });
  }

  void Connect(std::size_t disk) {
    ASSERT_OK_AND_ASSIGN(disks_[disk].peer, ConnectUnix(disks_[disk].path));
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
  void ExpectAck(std::uint32_t seq, std::uint64_t time) {
    absl::StatusOr<TimeTravelMessage> message = ReadHost();
    ASSERT_THAT(message, IsOk());
    EXPECT_EQ(*message,
              (TimeTravelMessage{
                  .op = TimeTravelOp::kAck, .seq = seq, .time = time}));
  }
  absl::Status SendDevice(std::size_t disk, std::uint32_t request,
                          const Bytes &payload = {}) {
    return WriteAll(disks_[disk].peer,
                    VhostMessage(request, kVhostUserVersion, payload));
  }
  absl::Status SendDeviceWithFd(std::size_t disk, std::uint32_t request,
                                const Bytes &payload,
                                const FileDescriptor &fd) {
    std::array<const FileDescriptor *, 1> fds = {&fd};
    return syscalls::sendmsg(disks_[disk].peer,
                             VhostMessage(request, kVhostUserVersion, payload),
                             fds)
        .status();
  }

  absl::Status WriteFlushRequest(std::size_t disk) {
    Bytes memory(kPageBytes);
    Put<std::uint64_t>(memory, kDescAt, kGuest + kRequestAt);
    Put<std::uint32_t>(memory, kDescAt + kDescLenAt, kBlkHeaderBytes);
    Put<std::uint16_t>(memory, kDescAt + kDescFlagsAt, kDescNext);
    Put<std::uint16_t>(memory, kDescAt + kDescNextAt, 1);
    Put<std::uint64_t>(memory, kDescAt + kDescBytes, kGuest + kStatusAt);
    Put<std::uint32_t>(memory, kDescAt + kDescBytes + kDescLenAt, 1);
    Put<std::uint16_t>(memory, kDescAt + kDescBytes + kDescFlagsAt, kDescWrite);
    Put<std::uint16_t>(memory, kAvailAt + kRingIdxOffset, 1);
    Put<std::uint32_t>(memory, kRequestAt, kFlushType);
    Put<std::uint8_t>(memory, kStatusAt, kUnwritten);
    return BackingPwrite(disks_[disk].guest_memory, memory.data(),
                         memory.size(), 0)
        .status();
  }

  // What virtio_uml sends at probe, up to enabling the ring, with a flush
  // request in the disk's guest memory.
  void WriteHandshake(std::size_t disk) {
    ASSERT_NO_FATAL_FAILURE(Connect(disk));
    ASSERT_THAT(WriteFlushRequest(disk), IsOk());
    ASSERT_OK_AND_ASSIGN(Pair channel,
                         syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    disks_[disk].backend_peer = std::move(channel.second);
    ASSERT_THAT(SendDevice(disk, kVhostUserSetProtocolFeatures,
                           AsBytes(kProtocolFeatures)),
                IsOk());
    ASSERT_THAT(SendDevice(disk, kSetOwner), IsOk());
    ASSERT_THAT(
        SendDeviceWithFd(disk, kVhostUserSetSlaveReqFd, {}, channel.first),
        IsOk());
    Bytes table = Concat(AsBytes<std::uint32_t>(1), AsBytes<std::uint32_t>(0));
    for (std::uint64_t word :
         {kGuest, std::uint64_t{kPageBytes}, kGuest, std::uint64_t{0}}) {
      table = Concat(std::move(table), AsBytes(word));
    }
    ASSERT_THAT(SendDeviceWithFd(disk, kVhostUserSetMemTable, table,
                                 disks_[disk].guest_memory),
                IsOk());
    ASSERT_THAT(SendDevice(disk, kVhostUserSetVringNum, State(0, kQueueSize)),
                IsOk());
    ASSERT_THAT(SendDevice(disk, kVhostUserSetVringBase, State(0, 0)), IsOk());
    Bytes addresses =
        Concat(AsBytes<std::uint32_t>(0), AsBytes<std::uint32_t>(0));
    for (std::uint64_t word : {kGuest + kDescAt, kGuest + kUsedAt,
                               kGuest + kAvailAt, std::uint64_t{0}}) {
      addresses = Concat(std::move(addresses), AsBytes(word));
    }
    ASSERT_THAT(SendDevice(disk, kVhostUserSetVringAddr, addresses), IsOk());
    ASSERT_THAT(SendDevice(disk, kVhostUserSetVringEnable, State(0, 1)),
                IsOk());
  }

  // Both disks set up, the guest started, and a flush kicked on each at
  // kKickTime; the guest then sleeps until kRequestedTime.
  void KickBothAndSleep() {
    StartRunner();
    ASSERT_NO_FATAL_FAILURE(WriteHandshake(0));
    ASSERT_NO_FATAL_FAILURE(WriteHandshake(1));
    ASSERT_THAT(SendGuest({.op = TimeTravelOp::kStart, .seq = 1, .time = 0}),
                IsOk());
    Bytes start_ack(kMessageBytes);
    ASSERT_OK_AND_ASSIGN(
        syscalls::ReceivedMessage ack,
        syscalls::recvmsg(time_travel_peer_, start_ack, kStartAckFds));
    ASSERT_EQ(ack.size, kMessageBytes);
    ASSERT_THAT(
        SendGuest({.op = TimeTravelOp::kUpdate, .seq = 2, .time = kKickTime}),
        IsOk());
    ASSERT_NO_FATAL_FAILURE(ExpectAck(2, 0));
    ASSERT_THAT(SendDevice(0, kVhostUserVringKick, State(0, 0)), IsOk());
    ASSERT_THAT(SendDevice(1, kVhostUserVringKick, State(0, 0)), IsOk());
    ASSERT_THAT(
        SendGuest(
            {.op = TimeTravelOp::kRequest, .seq = 3, .time = kRequestedTime}),
        IsOk());
    ASSERT_NO_FATAL_FAILURE(ExpectAck(3, 0));
    ASSERT_THAT(SendGuest({.op = TimeTravelOp::kWait, .seq = 4, .time = 0}),
                IsOk());
    ASSERT_NO_FATAL_FAILURE(ExpectAck(4, 0));
  }

  void ExpectCall(std::size_t disk) {
    Bytes call(kHeaderBytes + kVringStateBytes);
    ASSERT_THAT(ReadMessage(disks_[disk].backend_peer, call), IsOk());
    EXPECT_EQ(call, VhostMessage(kVhostUserSlaveVringCall,
                                 kVhostUserVersion | kNeedReply, State(0, 0)));
  }

  // Shared by the devices; null: no rules. Set by a test fixture that has
  // rules, before SetUp.
  RequestSchedule *schedule_ = nullptr;
  std::array<Disk, kDisks> disks_;
  CombinedLink *link_ = nullptr;
  std::unique_ptr<TimeTravelController> controller_;
  FileDescriptor time_travel_peer_;
  FileDescriptor time_travel_dup_;
  std::thread runner_;
  absl::Status run_status_;
};

TEST(CombinedLinkDisksCreateTest, RefusesNoDisksAndANullDisk) {
  ASSERT_OK_AND_ASSIGN(Pair pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSERT_OK_AND_ASSIGN(auto time_travel,
                       UnixTimeTravelLink::Create(std::move(pair.first)));
  EXPECT_THAT(CombinedLink::Create(std::move(time_travel), {}).status(),
              StatusIs(absl::StatusCode::kInvalidArgument));
  ASSERT_OK_AND_ASSIGN(Pair other,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSERT_OK_AND_ASSIGN(auto second,
                       UnixTimeTravelLink::Create(std::move(other.first)));
  EXPECT_THAT(CombinedLink::Create(std::move(second), {nullptr}).status(),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST_F(CombinedLinkDisksTest, ADeviceIndexPastTheLastDiskIsRefused) {
  EXPECT_THAT(link_->SetDevice(kDisks, nullptr),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

// The connections come in the order the guest makes them, not the order of
// the disks, and each is served before the next time-travel message.
TEST_F(CombinedLinkDisksTest, ConnectionsAreAcceptedInAnyOrder) {
  ASSERT_NO_FATAL_FAILURE(Connect(1));
  ASSERT_NO_FATAL_FAILURE(Connect(0));
  ASSERT_THAT(SendDevice(0, kVhostUserGetFeatures), IsOk());
  ASSERT_THAT(SendDevice(1, kVhostUserGetFeatures), IsOk());
  TimeTravelMessage request = {
      .op = TimeTravelOp::kRequest, .seq = kSomeSeq, .time = kKickTime};
  ASSERT_THAT(SendGuest(request), IsOk());
  ASSERT_OK_AND_ASSIGN(TimeTravelMessage received, link_->Receive());
  EXPECT_EQ(received, request);
  for (Disk &disk : disks_) {
    EXPECT_TRUE(disk.link->connected());
    EXPECT_TRUE(Readable(disk.peer));
  }
}

// Messages of both disks are served before the time-travel message, the
// lower index first: disk 1's unknown request would end Receive, and disk
// 0's was answered before it.
TEST_F(CombinedLinkDisksTest, DeviceMessagesAreServedInDiskOrder) {
  ASSERT_NO_FATAL_FAILURE(Connect(0));
  ASSERT_NO_FATAL_FAILURE(Connect(1));
  ASSERT_THAT(SendDevice(1, kUnknownRequest), IsOk());
  ASSERT_THAT(SendDevice(0, kVhostUserGetFeatures), IsOk());
  ASSERT_THAT(SendGuest({.op = TimeTravelOp::kRequest, .seq = 1, .time = 0}),
              IsOk());
  EXPECT_THAT(link_->Receive().status(),
              StatusIs(absl::StatusCode::kUnimplemented));
  EXPECT_TRUE(Readable(disks_[0].peer));
}

TEST_F(CombinedLinkDisksTest, ADeviceMessageOfADiskWithNoDeviceIsAnError) {
  ASSERT_THAT(link_->SetDevice(1, nullptr), IsOk());
  ASSERT_NO_FATAL_FAILURE(Connect(1));
  ASSERT_THAT(SendDevice(1, kVhostUserGetFeatures), IsOk());
  EXPECT_THAT(link_->Receive().status(),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

TEST_F(CombinedLinkDisksTest, OneDiskClosingWhenIdleIsSilent) {
  ASSERT_NO_FATAL_FAILURE(Connect(0));
  ASSERT_NO_FATAL_FAILURE(Connect(1));
  disks_[0].peer = FileDescriptor();
  TimeTravelMessage update = {
      .op = TimeTravelOp::kUpdate, .seq = 2, .time = kKickTime};
  ASSERT_THAT(SendGuest(update), IsOk());
  ASSERT_OK_AND_ASSIGN(TimeTravelMessage received, link_->Receive());
  EXPECT_EQ(received, update);
  // The other disk is still served.
  ASSERT_THAT(SendDevice(1, kVhostUserGetFeatures), IsOk());
  ASSERT_THAT(SendGuest(update), IsOk());
  ASSERT_OK_AND_ASSIGN(received, link_->Receive());
  EXPECT_EQ(received, update);
  EXPECT_TRUE(Readable(disks_[1].peer));
}

// The two disks share the controller, so a flush queued for either is I/O
// in flight when any disk closes, and when the time-travel socket does.
TEST_F(CombinedLinkDisksTest, ADiskClosingWithIoQueuedOnTheOtherIsDataLoss) {
  ASSERT_NO_FATAL_FAILURE(WriteHandshake(0));
  ASSERT_NO_FATAL_FAILURE(WriteHandshake(1));
  ASSERT_THAT(SendDevice(1, kVhostUserVringKick, State(0, 0)), IsOk());
  ASSERT_THAT(SendGuest({.op = TimeTravelOp::kUpdate, .seq = 2, .time = 0}),
              IsOk());
  // The kick is served before the update is returned, and queues the flush.
  ASSERT_THAT(link_->Receive(), IsOk());
  disks_[0].peer = FileDescriptor();
  ASSERT_THAT(SendGuest({.op = TimeTravelOp::kUpdate, .seq = 3, .time = 0}),
              IsOk());
  EXPECT_THAT(link_->Receive().status(),
              StatusIs(absl::StatusCode::kDataLoss,
                       testing::HasSubstr("I/O in flight")));
}

TEST_F(CombinedLinkDisksTest, ASecondDiskClosingWithItsIoQueuedIsDataLoss) {
  ASSERT_NO_FATAL_FAILURE(WriteHandshake(0));
  ASSERT_NO_FATAL_FAILURE(WriteHandshake(1));
  ASSERT_THAT(SendDevice(1, kVhostUserVringKick, State(0, 0)), IsOk());
  disks_[1].peer = FileDescriptor();
  ASSERT_THAT(SendGuest({.op = TimeTravelOp::kUpdate, .seq = 2, .time = 0}),
              IsOk());
  EXPECT_THAT(link_->Receive().status(),
              StatusIs(absl::StatusCode::kDataLoss,
                       testing::HasSubstr("I/O in flight")));
}

TEST_F(CombinedLinkDisksTest,
       TheTimeTravelSocketClosingWithIoQueuedOnADiskIsDataLoss) {
  ASSERT_NO_FATAL_FAILURE(WriteHandshake(0));
  ASSERT_NO_FATAL_FAILURE(WriteHandshake(1));
  ASSERT_THAT(SendDevice(1, kVhostUserVringKick, State(0, 0)), IsOk());
  time_travel_peer_ = FileDescriptor();
  EXPECT_THAT(link_->Receive().status(),
              StatusIs(absl::StatusCode::kDataLoss,
                       testing::HasSubstr("I/O in flight")));
}

// Both flushes are kicked at the same time; the fast disk's completes first
// (and calls the guest), and the slow disk's only after the guest has
// replied: the calendar is shared, so time order holds across disks.
TEST_F(CombinedLinkDisksTest, CompletionsOfBothDisksComeInTimeOrder) {
  ASSERT_NO_FATAL_FAILURE(KickBothAndSleep());

  ASSERT_NO_FATAL_FAILURE(ExpectCall(1));
  EXPECT_FALSE(Readable(disks_[0].backend_peer));
  ASSERT_THAT(SendGuest({.op = TimeTravelOp::kGet, .seq = 5, .time = 0}),
              IsOk());
  ASSERT_NO_FATAL_FAILURE(ExpectAck(5, kFastDone));
  ASSERT_THAT(WriteAll(disks_[1].backend_peer, ReplyToTheCall()), IsOk());

  ASSERT_NO_FATAL_FAILURE(ExpectCall(0));
  ASSERT_THAT(SendGuest({.op = TimeTravelOp::kGet, .seq = 6, .time = 0}),
              IsOk());
  ASSERT_NO_FATAL_FAILURE(ExpectAck(6, kSlowDone));
  ASSERT_THAT(WriteAll(disks_[0].backend_peer, ReplyToTheCall()), IsOk());

  // Both calls are answered: now the guest runs, to the time it asked for.
  ASSERT_OK_AND_ASSIGN(TimeTravelMessage run, ReadHost());
  EXPECT_EQ(run.op, TimeTravelOp::kRun);
  EXPECT_EQ(run.time, kRequestedTime);
  for (Disk &disk : disks_) {
    ASSERT_OK_AND_ASSIGN(Bytes after,
                         ReadFileBytes(disk.guest_memory, kPageBytes));
    EXPECT_EQ(after[kStatusAt], std::byte{0});
    EXPECT_EQ(after[kUsedAt + kRingIdxOffset], std::byte{1});
  }
  time_travel_peer_ = FileDescriptor();
  runner_.join();
  EXPECT_THAT(run_status_, StatusIs(absl::StatusCode::kOutOfRange));
}

// A rule across disks: the slow disk 0's flush completes before the fast
// disk 1's, which would be done at kFastDone, so that its completion comes
// at kSlowDone, after disk 0's.
class CombinedLinkDisksScheduleTest : public CombinedLinkDisksTest {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        schedule_value_,
        RequestSchedule::Parse("order disk 0 flush 0 before disk 1 flush 0",
                               kDisks));
    schedule_ = &schedule_value_;
    CombinedLinkDisksTest::SetUp();
  }

  RequestSchedule schedule_value_ = RequestSchedule::Parse("").value();
};

TEST_F(CombinedLinkDisksScheduleTest, ARuleOrdersCompletionsAcrossDisks) {
  ASSERT_NO_FATAL_FAILURE(KickBothAndSleep());

  ASSERT_NO_FATAL_FAILURE(ExpectCall(0));
  EXPECT_FALSE(Readable(disks_[1].backend_peer));
  ASSERT_THAT(SendGuest({.op = TimeTravelOp::kGet, .seq = 5, .time = 0}),
              IsOk());
  ASSERT_NO_FATAL_FAILURE(ExpectAck(5, kSlowDone));
  ASSERT_THAT(WriteAll(disks_[0].backend_peer, ReplyToTheCall()), IsOk());

  ASSERT_NO_FATAL_FAILURE(ExpectCall(1));
  ASSERT_THAT(SendGuest({.op = TimeTravelOp::kGet, .seq = 6, .time = 0}),
              IsOk());
  ASSERT_NO_FATAL_FAILURE(ExpectAck(6, kSlowDone));
  ASSERT_THAT(WriteAll(disks_[1].backend_peer, ReplyToTheCall()), IsOk());

  ASSERT_OK_AND_ASSIGN(TimeTravelMessage run, ReadHost());
  EXPECT_EQ(run.op, TimeTravelOp::kRun);
  EXPECT_EQ(run.time, kRequestedTime);
  EXPECT_THAT(schedule_value_.Unfinished(), testing::IsEmpty());
  time_travel_peer_ = FileDescriptor();
  runner_.join();
  EXPECT_THAT(run_status_, StatusIs(absl::StatusCode::kOutOfRange));
}

// While one disk's call is unanswered the guest is held, and the other
// disk's messages are still served.
TEST_F(CombinedLinkDisksTest, ADiskIsServedWhileTheOtherDisksCallIsHeld) {
  ASSERT_NO_FATAL_FAILURE(KickBothAndSleep());
  ASSERT_NO_FATAL_FAILURE(ExpectCall(1));

  ASSERT_THAT(SendDevice(0, kVhostUserGetFeatures), IsOk());
  Bytes reply(kHeaderBytes + kIntegerPayloadBytes);
  ASSERT_THAT(ReadMessage(disks_[0].peer, reply), IsOk());
  EXPECT_EQ(Bytes(reply.begin(), reply.begin() + sizeof(std::uint32_t)),
            AsBytes(kVhostUserGetFeatures));
  // The held call's reply, then the other's, end the hold.
  ASSERT_THAT(WriteAll(disks_[1].backend_peer, ReplyToTheCall()), IsOk());
  ASSERT_NO_FATAL_FAILURE(ExpectCall(0));
  ASSERT_THAT(WriteAll(disks_[0].backend_peer, ReplyToTheCall()), IsOk());
  ASSERT_OK_AND_ASSIGN(TimeTravelMessage run, ReadHost());
  EXPECT_EQ(run.op, TimeTravelOp::kRun);
}

// A disk closing its backend channel with its call unanswered is a loss,
// whichever disk it is.
TEST_F(CombinedLinkDisksTest,
       ABackendChannelClosingWithItsCallUnansweredIsDataLoss) {
  ASSERT_NO_FATAL_FAILURE(KickBothAndSleep());
  ASSERT_NO_FATAL_FAILURE(ExpectCall(1));
  disks_[1].backend_peer = FileDescriptor();
  runner_.join();
  EXPECT_THAT(run_status_, StatusIs(absl::StatusCode::kDataLoss,
                                    testing::HasSubstr("I/O in flight")));
}

}  // namespace
}  // namespace dcfs
