// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of the real links of the time-travel controller and the
// vhost-user device (row F1540, step 7a), over socketpair()s: the test plays
// the guest on the other end. Every wait is on a descriptor the test
// controls, and a peer that must end a read closes its end.
#include <sys/socket.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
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
#include "test/qemu/request_schedule.h"
#include "test/qemu/socket_io.h"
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
                       BackingRead(peer_, wire.data(), wire.size()));
  EXPECT_EQ(count, kTimeTravelMessageBytes);
}

TEST_F(TimeTravelLinkTest, StartAckCarriesTheSharedPageAndALogFd) {
  Bytes page(kPageBytes);
  page[kMarkerAt] = kMarker;
  TimeTravelMessage ack = {
      .op = TimeTravelOp::kAck, .seq = kSomeSeq, .time = 0};
  ASSERT_THAT(link_->SendStartAck(ack, page), IsOk());

  Bytes wire(kTimeTravelMessageBytes);
  ASSERT_OK_AND_ASSIGN(syscalls::ReceivedMessage received,
                       syscalls::recvmsg(peer_, wire, kStartAckFds));
  EXPECT_EQ(received.size, kTimeTravelMessageBytes);
  EXPECT_EQ(wire, AsBytes(ack));
  ASSERT_EQ(received.fds.size(), 2u);
  ASSERT_OK_AND_ASSIGN(Bytes shared,
                       ReadFileBytes(received.fds[0], kPageBytes));
  EXPECT_EQ(shared, page);
  // The page is version 0 (the first four bytes): messages, not shared memory.
  EXPECT_EQ(shared[0], std::byte{0});
  // The log fd takes writes (it is /dev/null).
  EXPECT_THAT(BackingWrite(received.fds[1], "x", 1).status(), IsOk());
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
      BackingPwrite(memfd, contents.data(), contents.size(), 0));
  ASSERT_EQ(written, contents.size());
  std::array<const FileDescriptor *, 1> fds = {&memfd};
  ASSERT_THAT(syscalls::sendmsg(peer_,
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
  std::ranges::copy(AsBytes(huge), header.begin() + kHeaderSizeAt);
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
      syscalls::sendmsg(
          peer_, VhostMessage(kVhostUserSetSlaveReqFd, kVhostUserVersion, {}),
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
  ASSERT_THAT(BackingFtruncate(memfd, 3 * kPageBytes), IsOk());
  Bytes marker = ToBytes("second page");
  ASSERT_THAT(
      BackingPwrite(memfd, marker.data(), marker.size(), kPageBytes).status(),
      IsOk());
  int number = DescriptorNumbers(std::span(&memfd, 1))[0];
  MappedGuestMemory memory;
  ASSERT_OK_AND_ASSIGN(std::span<std::byte> mapped,
                       memory.Map(number, kPageBytes, 2 * kPageBytes));
  ASSERT_EQ(mapped.size(), 2 * kPageBytes);
  EXPECT_EQ(Bytes(mapped.begin(),
                  mapped.begin() + static_cast<std::ptrdiff_t>(marker.size())),
            marker);

  // MAP_SHARED: the device's write is the file's.
  mapped[kPageBytes] = kDeviceWrote;
  ASSERT_OK_AND_ASSIGN(Bytes file, ReadFileBytes(memfd, 3 * kPageBytes));
  EXPECT_EQ(file[2 * kPageBytes], kDeviceWrote);
}

TEST(MappedGuestMemoryTest, ARefusedMappingIsAnError) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor memfd, MemfdCreate("guest", 0));
  ASSERT_THAT(BackingFtruncate(memfd, kPageBytes), IsOk());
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
  ASSERT_THAT(BackingFtruncate(memfd, kPageBytes), IsOk());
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
    ASSERT_THAT(BackingFtruncate(image, kImageBytes), IsOk());
    ASSERT_OK_AND_ASSIGN(image_, syscalls::dup(image));
    ASSERT_OK_AND_ASSIGN(store_, FileBlockStore::Create(std::move(image),
                                                        WriteCache::kVolatile));
  }

  // Sector `sector` as the image file holds it (the media, not the cache).
  Bytes OnMedia(std::uint64_t sector) {
    Bytes out(kSectorBytes);
    EXPECT_THAT(BackingPread(image_, out.data(), out.size(),
                             static_cast<off_t>(sector * kSectorBytes))
                    .status(),
                IsOk());
    return out;
  }
  // Sector `sector` as the store reads it back.
  Bytes ReadBack(std::uint64_t sector) {
    Bytes out(kSectorBytes);
    EXPECT_THAT(store_->Read(sector * kSectorBytes, out), IsOk());
    return out;
  }
  // `count` sectors as request `request` at `sector`, in one piece, each
  // sector filled with its own byte: `first`, then the bytes after it.
  void WriteNumbered(std::uint64_t request, std::uint64_t sector,
                     std::uint64_t count, std::uint8_t first) {
    ASSERT_THAT(
        store_->Write(request, sector * kSectorBytes, Numbered(count, first)),
        IsOk());
  }
  static Bytes Numbered(std::uint64_t count, std::uint8_t first) {
    Bytes data;
    for (std::uint64_t i = 0; i < count; ++i) {
      data.insert(data.end(), kSectorBytes, static_cast<std::byte>(first + i));
    }
    return data;
  }
  // `count` sectors read back from `sector`, in one read.
  Bytes ReadSectors(std::uint64_t sector, std::uint64_t count) {
    Bytes out(count * kSectorBytes);
    EXPECT_THAT(store_->Read(sector * kSectorBytes, out), IsOk());
    return out;
  }
  // `count` sectors of `fill`, written as request `request` at `sector` in
  // two pieces when it has more than one sector, as a chain of buffers is.
  void WriteSectors(std::uint64_t request, std::uint64_t sector,
                    std::uint64_t count, std::byte fill) {
    Bytes data(count * kSectorBytes, fill);
    std::span<const std::byte> all(data);
    std::uint64_t split = count > 1 ? kSectorBytes : all.size();
    ASSERT_THAT(store_->Write(request, sector * kSectorBytes, all.first(split)),
                IsOk());
    if (split == all.size()) return;
    ASSERT_THAT(
        store_->Write(request, (sector + 1) * kSectorBytes, all.subspan(split)),
        IsOk());
  }

  FileDescriptor image_;
  std::unique_ptr<FileBlockStore> store_;
};

TEST_F(FileBlockStoreTest, SizeIsTheFilesAndWhatWasWrittenReadsBack) {
  EXPECT_EQ(store_->size_bytes(), kImageBytes);
  Bytes data = ToBytes("sector data");
  ASSERT_THAT(store_->Write(0, kSectorBytes, data), IsOk());
  ASSERT_THAT(store_->Flush(store_->FlushPoint()), IsOk());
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

constexpr std::byte kOld{0x11};
constexpr std::byte kNew{0x22};
constexpr std::uint8_t kFirstWrite = 0x30;
constexpr std::uint8_t kSecondWrite = 0x40;
// A sector, as an iterator step.
constexpr auto kStep = static_cast<std::ptrdiff_t>(kSectorBytes);

// With no cache (a run with no cut) a write reaches the image at once.
TEST(FileBlockStoreWriteThroughTest, AWriteReachesTheImageAtOnce) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor image, MemfdCreate("image", 0));
  ASSERT_THAT(BackingFtruncate(image, kImageBytes), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor media, syscalls::dup(image));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<FileBlockStore> store,
                       FileBlockStore::Create(std::move(image)));
  Bytes data(kSectorBytes, kNew);
  ASSERT_THAT(store->Write(0, kSectorBytes, data), IsOk());
  ASSERT_OK_AND_ASSIGN(Bytes file, ReadFileBytes(media, 2 * kSectorBytes));
  EXPECT_EQ(Bytes(file.begin() + kStep, file.end()), data);
}

// A read that starts inside a cached write takes the bytes at its offset.
TEST_F(FileBlockStoreTest, AReadFromTheMiddleOfACachedWrite) {
  constexpr std::uint64_t kFour = 4;
  WriteNumbered(0, 0, kFour, kFirstWrite);
  Bytes want = Numbered(kFour, kFirstWrite);
  EXPECT_EQ(ReadSectors(1, 2), Bytes(want.begin() + kStep, want.end() - kStep));
}

// A read across two cached writes puts each at its place in the result.
TEST_F(FileBlockStoreTest, AReadAcrossTwoCachedWrites) {
  WriteNumbered(0, 0, 2, kFirstWrite);
  WriteNumbered(1, 2, 2, kSecondWrite);
  Bytes want = Numbered(1, kFirstWrite + 1);
  Bytes second = Numbered(1, kSecondWrite);
  want.insert(want.end(), second.begin(), second.end());
  EXPECT_EQ(ReadSectors(1, 2), want);
}

// A later write over part of an earlier one wins where they overlap.
TEST_F(FileBlockStoreTest, AReadOfAWritePartlyOverwrittenByALaterOne) {
  constexpr std::uint64_t kFour = 4;
  WriteNumbered(0, 0, kFour, kFirstWrite);
  WriteNumbered(1, 2, 1, kSecondWrite);
  Bytes want = Numbered(kFour, kFirstWrite);
  Bytes later = Numbered(1, kSecondWrite);
  absl::c_copy(later, want.begin() + (2 * kStep));
  EXPECT_EQ(ReadSectors(1, kFour - 1), Bytes(want.begin() + kStep, want.end()));
}

// A completed write stays in the cache, off the media, and reads back.
TEST_F(FileBlockStoreTest, AWriteIsHeldInTheCacheAndReadsBack) {
  WriteSectors(0, 1, 1, kOld);
  EXPECT_EQ(OnMedia(1), Bytes(kSectorBytes));
  EXPECT_EQ(ReadBack(1), Bytes(kSectorBytes, kOld));
  // The latest of two writes to one sector is what a read sees.
  WriteSectors(1, 1, 1, kNew);
  EXPECT_EQ(ReadBack(1), Bytes(kSectorBytes, kNew));
}

// A flush persists the writes taken before its point, and no later one.
TEST_F(FileBlockStoreTest, AFlushPersistsExactlyTheWritesBeforeItsPoint) {
  WriteSectors(0, 1, 1, kOld);
  std::uint64_t point = store_->FlushPoint();
  WriteSectors(1, 2, 1, kNew);
  ASSERT_THAT(store_->Flush(point), IsOk());
  EXPECT_EQ(OnMedia(1), Bytes(kSectorBytes, kOld));
  EXPECT_EQ(OnMedia(2), Bytes(kSectorBytes));
  EXPECT_EQ(ReadBack(2), Bytes(kSectorBytes, kNew));
}

// The end of a run whose cut never came writes the cache out, in order.
TEST_F(FileBlockStoreTest, WriteOutPutsTheCachedWritesOnTheImage) {
  WriteSectors(0, 1, 1, kOld);
  WriteSectors(1, 1, 1, kNew);
  WriteSectors(2, 2, 1, kOld);
  ASSERT_THAT(store_->WriteOut(store_->FlushPoint()), IsOk());
  EXPECT_EQ(OnMedia(1), Bytes(kSectorBytes, kNew));
  EXPECT_EQ(OnMedia(2), Bytes(kSectorBytes, kOld));
}

TEST_F(FileBlockStoreTest, ACutWithNoKeptWriteDropsEveryUnflushedWrite) {
  WriteSectors(0, 1, 1, kOld);
  ASSERT_THAT(store_->Flush(store_->FlushPoint()), IsOk());
  WriteSectors(1, 1, 1, kNew);
  WriteSectors(2, 2, 1, kNew);
  ASSERT_THAT(store_->Cut({}), IsOk());
  EXPECT_EQ(OnMedia(1), Bytes(kSectorBytes, kOld));
  EXPECT_EQ(OnMedia(2), Bytes(kSectorBytes));
}

TEST_F(FileBlockStoreTest, ACutPersistsJustTheKeptWrite) {
  WriteSectors(0, 1, 1, kOld);
  WriteSectors(1, 2, 1, kNew);
  std::vector<CutKeep> keep = {
      {.request = 1, .name = "second", .sectors = std::nullopt}};
  ASSERT_THAT(store_->Cut(keep), IsOk());
  EXPECT_EQ(OnMedia(1), Bytes(kSectorBytes));
  EXPECT_EQ(OnMedia(2), Bytes(kSectorBytes, kNew));
}

// A torn write: of a four-sector write in two pieces, only sectors 1 and 3
// reached the media.
TEST_F(FileBlockStoreTest, ASectorMaskPersistsOnlyTheNamedSectors) {
  constexpr std::uint64_t kAt = 4;
  constexpr std::uint64_t kLength = 4;
  constexpr std::uint64_t kLast = kLength - 1;
  WriteSectors(0, kAt, kLength, kNew);
  std::vector<CutKeep> keep = {
      {.request = 0,
       .name = "torn",
       .sectors = std::vector<SectorRange>{{.first = 1, .last = 1},
                                           {.first = kLast, .last = kLast}}}};
  ASSERT_THAT(store_->Cut(keep), IsOk());
  EXPECT_EQ(OnMedia(kAt), Bytes(kSectorBytes));
  EXPECT_EQ(OnMedia(kAt + 1), Bytes(kSectorBytes, kNew));
  EXPECT_EQ(OnMedia(kAt + 2), Bytes(kSectorBytes));
  EXPECT_EQ(OnMedia(kAt + kLast), Bytes(kSectorBytes, kNew));
}

// Two kept writes to one sector both reached the media, the later last; a
// keep-set of the earlier alone leaves its data (cachefs_wal.tla: a crash
// may leave any content written since the sync).
TEST_F(FileBlockStoreTest, OfTwoKeptWritesToASectorTheLaterLands) {
  WriteSectors(0, 1, 1, kOld);
  WriteSectors(1, 1, 1, kNew);
  std::vector<CutKeep> both = {
      {.request = 1, .name = "later", .sectors = std::nullopt},
      {.request = 0, .name = "earlier", .sectors = std::nullopt}};
  ASSERT_THAT(store_->Cut(both), IsOk());
  EXPECT_EQ(OnMedia(1), Bytes(kSectorBytes, kNew));

  constexpr std::uint64_t kEarlier = 2;
  constexpr std::uint64_t kLater = kEarlier + 1;
  WriteSectors(kEarlier, 2, 1, kOld);
  WriteSectors(kLater, 2, 1, kNew);
  std::vector<CutKeep> earlier = {
      {.request = kEarlier, .name = "earlier", .sectors = std::nullopt}};
  ASSERT_THAT(store_->Cut(earlier), IsOk());
  EXPECT_EQ(OnMedia(2), Bytes(kSectorBytes, kOld));
}

// A keep-set that cannot be applied leaves the media as it was.
TEST_F(FileBlockStoreTest, AKeepSetThatCannotBeAppliedIsRefusedByName) {
  constexpr std::uint64_t kUnflushedAt = 3;
  WriteSectors(0, 1, 2, kNew);
  ASSERT_THAT(store_->Flush(store_->FlushPoint()), IsOk());
  WriteSectors(1, kUnflushedAt, 2, kNew);
  std::vector<CutKeep> flushed = {
      {.request = 0, .name = "disk 0 write 0", .sectors = std::nullopt}};
  EXPECT_THAT(store_->Cut(flushed),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       testing::HasSubstr("disk 0 write 0")));
  std::vector<CutKeep> past_end = {
      {.request = 1,
       .name = "disk 0 write 1",
       .sectors = std::vector<SectorRange>{{.first = 0, .last = 2}}}};
  EXPECT_THAT(store_->Cut(past_end),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       testing::HasSubstr("disk 0 write 1")));
  EXPECT_EQ(OnMedia(kUnflushedAt), Bytes(kSectorBytes));
  EXPECT_EQ(ReadBack(kUnflushedAt), Bytes(kSectorBytes, kNew));
}

}  // namespace
}  // namespace dcfs
