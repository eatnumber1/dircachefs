// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of the real links of the time-travel controller and the
// vhost-user device (row F1540, step 7a), over socketpair()s: the test plays
// the guest on the other end. Every wait is on a descriptor the test
// controls, and a peer that must end a read closes its end.
#include <sys/socket.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/syscalls_extra.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/link_test_wire.h"
#include "test/qemu/socket_io.h"
#include "test/qemu/time_travel_controller.h"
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

constexpr std::uint32_t kSomeSeq = 7;
constexpr std::uint64_t kSomeTime = 123456789012;
constexpr std::size_t kPageBytes = 4096;
constexpr std::size_t kTimeTravelMessageBytes = 16;
constexpr std::size_t kVhostHeaderBytes = 12;
// UM_TIMETRAVEL_MAX_FDS: the memfd and the log fd.
constexpr std::size_t kStartAckFds = 2;
// struct vhost_user_header: the payload's size is its third word.
constexpr std::size_t kHeaderSizeAt = 8;
constexpr std::size_t kMarkerAt = 100;
constexpr std::byte kMarker{0x5a};
constexpr std::byte kDeviceWrote{0x7e};
constexpr std::uint32_t kSomeFlags = 9;
constexpr std::uint32_t kLongPayloadBytes = 16;
constexpr std::size_t kCutPayloadBytes = 4;
constexpr std::size_t kImageBytes = 8192;
constexpr std::uint64_t kSectorBytes = 512;
constexpr std::size_t kLongRead = 16;

// ---- UnixTimeTravelLink ---------------------------------------------------

class TimeTravelLinkTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(Pair pair,
                         syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    peer_ = std::move(pair.second);
    ASSERT_OK_AND_ASSIGN(link_,
                         UnixTimeTravelLink::Create(std::move(pair.first)));
  }

  std::unique_ptr<UnixTimeTravelLink> link_;
  FileDescriptor peer_;
};

TEST_F(TimeTravelLinkTest, CreateRefusesAClosedDescriptor) {
  EXPECT_THAT(UnixTimeTravelLink::Create(FileDescriptor()).status(),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST_F(TimeTravelLinkTest, AMessageRoundTrips) {
  TimeTravelMessage from_guest = {
      .op = TimeTravelOp::kRequest, .seq = kSomeSeq, .time = kSomeTime};
  ASSERT_THAT(WriteAll(peer_, AsBytes(from_guest)), IsOk());
  ASSERT_OK_AND_ASSIGN(TimeTravelMessage received, link_->Receive());
  EXPECT_EQ(received, from_guest);

  TimeTravelMessage to_guest = {
      .op = TimeTravelOp::kRun, .seq = kSomeSeq + 1, .time = kSomeTime + 1};
  ASSERT_THAT(link_->Send(to_guest), IsOk());
  Bytes wire(kTimeTravelMessageBytes);
  ASSERT_THAT(ReadMessage(peer_, wire), IsOk());
  EXPECT_EQ(wire, AsBytes(to_guest));
}

TEST_F(TimeTravelLinkTest, TheWireMessageIsSixteenBytes) {
  static_assert(sizeof(TimeTravelMessage) == kTimeTravelMessageBytes);
  ASSERT_THAT(link_->Send({.op = TimeTravelOp::kAck, .seq = 1, .time = 2}),
              IsOk());
  Bytes wire(kTimeTravelMessageBytes + 1);
  ASSERT_OK_AND_ASSIGN(std::size_t count,
                       backing::BackingRead(peer_, wire.data(), wire.size()));
  EXPECT_EQ(count, kTimeTravelMessageBytes);
}

TEST_F(TimeTravelLinkTest, StartAckCarriesTheSharedPageAndALogFd) {
  Bytes page(kPageBytes);
  page[kMarkerAt] = kMarker;
  TimeTravelMessage ack = {
      .op = TimeTravelOp::kAck, .seq = kSomeSeq, .time = 0};
  ASSERT_THAT(link_->SendStartAck(ack, page), IsOk());

  Bytes wire(kTimeTravelMessageBytes);
  ASSERT_OK_AND_ASSIGN(ReceivedMessage received,
                       Recvmsg(peer_, wire, kStartAckFds));
  EXPECT_EQ(received.size, kTimeTravelMessageBytes);
  EXPECT_EQ(wire, AsBytes(ack));
  ASSERT_EQ(received.fds.size(), 2u);
  ASSERT_OK_AND_ASSIGN(Bytes shared,
                       ReadFileBytes(received.fds[0], kPageBytes));
  EXPECT_EQ(shared, page);
  // The page is version 0 (the first four bytes): messages, not shared memory.
  EXPECT_EQ(shared[0], std::byte{0});
  // The log fd takes writes (it is /dev/null).
  EXPECT_THAT(backing::BackingWrite(received.fds[1], "x", 1).status(), IsOk());
}

TEST_F(TimeTravelLinkTest, AClosedPeerIsAnErrorNotAWait) {
  peer_ = FileDescriptor();
  EXPECT_THAT(link_->Receive().status(),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST_F(TimeTravelLinkTest, AShortMessageThenCloseIsDataLoss) {
  ASSERT_THAT(WriteAll(peer_, Bytes(kCutPayloadBytes)), IsOk());
  peer_ = FileDescriptor();
  EXPECT_THAT(link_->Receive().status(), StatusIs(absl::StatusCode::kDataLoss));
}

TEST_F(TimeTravelLinkTest, SendingToAClosedPeerIsAStatusNotASignal) {
  peer_ = FileDescriptor();
  EXPECT_FALSE(
      link_->Send({.op = TimeTravelOp::kRun, .seq = 1, .time = 0}).ok());
}

// ---- UnixVhostUserLink ----------------------------------------------------

class VhostUserLinkTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(Pair pair,
                         syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    peer_ = std::move(pair.second);
    ASSERT_OK_AND_ASSIGN(link_,
                         UnixVhostUserLink::Create(std::move(pair.first)));
  }

  std::unique_ptr<UnixVhostUserLink> link_;
  FileDescriptor peer_;
};

TEST_F(VhostUserLinkTest, CreateRefusesAClosedDescriptor) {
  EXPECT_THAT(UnixVhostUserLink::Create(FileDescriptor()).status(),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST_F(VhostUserLinkTest, AMessageWithAPayloadAndAnFdArrivesIntact) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor memfd, MemfdCreate("payload", 0));
  Bytes contents = ToBytes("hello");
  ASSERT_OK_AND_ASSIGN(
      std::size_t written,
      backing::BackingPwrite(memfd, contents.data(), contents.size(), 0));
  ASSERT_EQ(written, contents.size());
  std::array<const FileDescriptor *, 1> fds = {&memfd};
  ASSERT_THAT(Sendmsg(peer_,
                      VhostMessage(kVhostUserSetMemTable, kSomeFlags,
                                   ToBytes("abcdef")),
                      fds),
              IsOk());
  ASSERT_THAT(
      WriteAll(peer_, VhostMessage(kVhostUserVringKick, kVhostUserVersion, {})),
      IsOk());

  ASSERT_OK_AND_ASSIGN(VhostUserMessage message, link_->ReceiveMessage());
  EXPECT_EQ(message.request, kVhostUserSetMemTable);
  EXPECT_EQ(message.flags, kSomeFlags);
  EXPECT_EQ(message.payload, ToBytes("abcdef"));
  ASSERT_EQ(message.fds.size(), 1u);
  BorrowedFd received(message.fds[0]);
  ASSERT_OK_AND_ASSIGN(Bytes read_back,
                       ReadFileBytes(received.get(), contents.size()));
  EXPECT_EQ(read_back, contents);

  // The next message has no payload and no descriptor.
  ASSERT_OK_AND_ASSIGN(VhostUserMessage kick, link_->ReceiveMessage());
  EXPECT_EQ(kick.request, kVhostUserVringKick);
  EXPECT_TRUE(kick.payload.empty());
  EXPECT_TRUE(kick.fds.empty());
}

TEST_F(VhostUserLinkTest, AClosedPeerIsOutOfRange) {
  peer_ = FileDescriptor();
  EXPECT_THAT(link_->ReceiveMessage().status(),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST_F(VhostUserLinkTest, ACloseInsideAHeaderIsDataLoss) {
  ASSERT_THAT(WriteAll(peer_, Bytes(kCutPayloadBytes)), IsOk());
  peer_ = FileDescriptor();
  EXPECT_THAT(link_->ReceiveMessage().status(),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST_F(VhostUserLinkTest, APayloadCutShortIsDataLoss) {
  Bytes message = VhostMessage(kVhostUserSetMemTable, kVhostUserVersion,
                               Bytes(kLongPayloadBytes));
  message.resize(kVhostHeaderBytes + kCutPayloadBytes);
  ASSERT_THAT(WriteAll(peer_, message), IsOk());
  peer_ = FileDescriptor();
  EXPECT_THAT(link_->ReceiveMessage().status(),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST_F(VhostUserLinkTest, ADeclaredPayloadBeyondTheLimitIsRefused) {
  Bytes header = VhostMessage(kVhostUserSetMemTable, kVhostUserVersion, {});
  std::uint32_t huge = UnixVhostUserLink::kMaxPayloadBytes + 1;
  std::memcpy(header.data() + kHeaderSizeAt, &huge, sizeof huge);
  ASSERT_THAT(WriteAll(peer_, header), IsOk());
  EXPECT_THAT(link_->ReceiveMessage().status(),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST_F(VhostUserLinkTest, ReplyIsOneHeaderAndItsPayload) {
  Bytes payload(kIntegerPayloadBytes, std::byte{1});
  ASSERT_THAT(link_->Reply({.request = kVhostUserGetFeatures,
                            .flags = kSomeFlags,
                            .payload = payload,
                            .fds = {}}),
              IsOk());
  Bytes wire(kVhostHeaderBytes + kIntegerPayloadBytes);
  ASSERT_THAT(ReadMessage(peer_, wire), IsOk());
  EXPECT_EQ(wire, VhostMessage(kVhostUserGetFeatures, kSomeFlags, payload));
  EXPECT_THAT(link_->Reply({.request = kVhostUserGetFeatures,
                            .flags = kSomeFlags,
                            .payload = {},
                            .fds = {3}}),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST_F(VhostUserLinkTest, TheBackendChannelIsTheFdOfSetSlaveReqFd) {
  VhostUserMessage call = {.request = kVhostUserSlaveVringCall,
                           .flags = kSomeFlags,
                           .payload = Bytes(kIntegerPayloadBytes),
                           .fds = {}};
  EXPECT_THAT(link_->SendBackendRequest(call),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  EXPECT_THAT(link_->ReceiveBackendMessage().status(),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  EXPECT_EQ(link_->backend(), nullptr);

  ASSERT_OK_AND_ASSIGN(Pair channel,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  std::array<const FileDescriptor *, 1> fds = {&channel.first};
  ASSERT_THAT(
      Sendmsg(peer_,
              VhostMessage(kVhostUserSetSlaveReqFd, kVhostUserVersion, {}),
              fds),
      IsOk());
  ASSERT_OK_AND_ASSIGN(VhostUserMessage set, link_->ReceiveMessage());
  EXPECT_EQ(set.request, kVhostUserSetSlaveReqFd);
  EXPECT_NE(link_->backend(), nullptr);

  ASSERT_THAT(link_->SendBackendRequest(call), IsOk());
  Bytes wire(kVhostHeaderBytes + kIntegerPayloadBytes);
  ASSERT_THAT(ReadMessage(channel.second, wire), IsOk());
  EXPECT_EQ(wire, VhostMessage(kVhostUserSlaveVringCall, kSomeFlags,
                               Bytes(kIntegerPayloadBytes)));

  Bytes reply_payload = AsBytes<std::uint64_t>(0);
  ASSERT_THAT(WriteAll(channel.second,
                       VhostMessage(kVhostUserSlaveVringCall,
                                    kVhostUserVersion | kVhostUserFlagReply,
                                    reply_payload)),
              IsOk());
  ASSERT_OK_AND_ASSIGN(VhostUserMessage reply, link_->ReceiveBackendMessage());
  EXPECT_EQ(reply.request, kVhostUserSlaveVringCall);
  EXPECT_EQ(reply.flags, kVhostUserVersion | kVhostUserFlagReply);
  EXPECT_EQ(reply.payload, reply_payload);
}

// ---- MappedGuestMemory and FileBlockStore ---------------------------------

TEST(MappedGuestMemoryTest, MapsAtANonZeroOffsetAndSeesThePeersWrites) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor memfd, MemfdCreate("guest", 0));
  ASSERT_THAT(backing::BackingFtruncate(memfd, 3 * kPageBytes), IsOk());
  Bytes marker = ToBytes("second page");
  ASSERT_THAT(
      backing::BackingPwrite(memfd, marker.data(), marker.size(), kPageBytes)
          .status(),
      IsOk());
  int number = DescriptorNumbers(std::span(&memfd, 1))[0];
  MappedGuestMemory memory;
  ASSERT_OK_AND_ASSIGN(std::span<std::byte> mapped,
                       memory.Map(number, kPageBytes, 2 * kPageBytes));
  ASSERT_EQ(mapped.size(), 2 * kPageBytes);
  EXPECT_EQ(Bytes(mapped.begin(), mapped.begin() + marker.size()), marker);

  // MAP_SHARED: the device's write is the file's.
  mapped[kPageBytes] = kDeviceWrote;
  ASSERT_OK_AND_ASSIGN(Bytes file, ReadFileBytes(memfd, 3 * kPageBytes));
  EXPECT_EQ(file[2 * kPageBytes], kDeviceWrote);
}

TEST(MappedGuestMemoryTest, ARefusedMappingIsAnError) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor memfd, MemfdCreate("guest", 0));
  ASSERT_THAT(backing::BackingFtruncate(memfd, kPageBytes), IsOk());
  int number = DescriptorNumbers(std::span(&memfd, 1))[0];
  MappedGuestMemory memory;
  EXPECT_THAT(memory.Map(number, 0, 0).status(),
              StatusIs(absl::StatusCode::kInvalidArgument));
  // An offset that is not a page multiple is EINVAL.
  EXPECT_THAT(memory.Map(number, 1, kPageBytes - 1).status(),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

// A shared mapping past the end of the file maps, and the first access past
// it is SIGBUS; the device reads and writes guest memory, so it must refuse.
TEST(MappedGuestMemoryTest, ARegionPastTheEndOfTheFileIsRefused) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor memfd, MemfdCreate("guest", 0));
  ASSERT_THAT(backing::BackingFtruncate(memfd, kPageBytes), IsOk());
  int number = DescriptorNumbers(std::span(&memfd, 1))[0];
  MappedGuestMemory memory;
  EXPECT_THAT(memory.Map(number, 0, 2 * kPageBytes).status(),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(memory.Map(number, kPageBytes, kPageBytes).status(),
              StatusIs(absl::StatusCode::kInvalidArgument));
  // offset + size overflows 64 bits.
  EXPECT_THAT(memory.Map(number, kPageBytes, UINT64_MAX).status(),
              StatusIs(absl::StatusCode::kInvalidArgument));
  // The whole file maps.
  EXPECT_THAT(memory.Map(number, 0, kPageBytes).status(), IsOk());
}

class FileBlockStoreTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(FileDescriptor image, MemfdCreate("image", 0));
    ASSERT_THAT(backing::BackingFtruncate(image, kImageBytes), IsOk());
    ASSERT_OK_AND_ASSIGN(store_, FileBlockStore::Create(std::move(image)));
  }

  std::unique_ptr<FileBlockStore> store_;
};

TEST_F(FileBlockStoreTest, SizeIsTheFilesAndWhatWasWrittenReadsBack) {
  EXPECT_EQ(store_->size_bytes(), kImageBytes);
  Bytes data = ToBytes("sector data");
  ASSERT_THAT(store_->Write(kSectorBytes, data), IsOk());
  ASSERT_THAT(store_->Flush(), IsOk());
  Bytes out(data.size());
  ASSERT_THAT(store_->Read(kSectorBytes, out), IsOk());
  EXPECT_EQ(out, data);
  Bytes before(kCutPayloadBytes);
  ASSERT_THAT(store_->Read(kSectorBytes - kCutPayloadBytes, before), IsOk());
  EXPECT_EQ(before, Bytes(kCutPayloadBytes));
}

TEST_F(FileBlockStoreTest, AReadPastTheEndIsOutOfRange) {
  Bytes out(kLongRead);
  EXPECT_THAT(store_->Read(kImageBytes - kIntegerPayloadBytes, out),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST_F(FileBlockStoreTest, CreateRefusesAClosedDescriptor) {
  EXPECT_THAT(FileBlockStore::Create(FileDescriptor()).status(),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

}  // namespace
}  // namespace dcfs
