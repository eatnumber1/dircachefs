// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of the combined link when the guest connects to the device late
// (row F1540, step 7b): UML connects to the vhost-user socket only after it
// has started on the time-travel one. Real AF_UNIX listening sockets, a peer
// written here that plays the guest, and no sleeps: every wait is on a
// socket the peer controls.
#include <sys/socket.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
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

constexpr std::size_t kHeaderBytes = 12;
constexpr std::size_t kImageSectors = 16;
constexpr std::uint64_t kEpoch = 1'700'000'000'000'000'000;
constexpr int kBacklog = 1;
constexpr std::uint32_t kUpdateSeq = 2;
constexpr std::uint32_t kRequestSeq = 3;
constexpr std::uint64_t kUpdateTime = 1000;
constexpr std::uint64_t kRequestTime = 2000;

class CombinedLinkAcceptTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(auto time_travel,
                         syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    time_travel_peer_ = std::move(time_travel.second);
    ASSERT_OK_AND_ASSIGN(std::string directory,
                         MakeTempDirectory("/tmp", "accept"));
    path_ = absl::StrCat(directory, "/vu.sock");
    ASSERT_OK_AND_ASSIGN(FileDescriptor listener, ListenUnix(path_, kBacklog));
    ASSERT_OK_AND_ASSIGN(
        auto time_travel_link,
        UnixTimeTravelLink::Create(std::move(time_travel.first)));
    ASSERT_OK_AND_ASSIGN(vhost_user_link_, UnixVhostUserLink::CreateListening(
                                               std::move(listener)));
    ASSERT_OK_AND_ASSIGN(auto link,
                         CombinedLink::Create(std::move(time_travel_link),
                                              {vhost_user_link_.get()}));
    link_ = link.get();
    ASSERT_OK_AND_ASSIGN(controller_,
                         TimeTravelController::Create(std::move(link), kEpoch));
    ASSERT_OK_AND_ASSIGN(FileDescriptor image, MemfdCreate("image", 0));
    ASSERT_THAT(BackingFtruncate(image, kImageSectors * kBlkSectorBytes),
                IsOk());
    ASSERT_OK_AND_ASSIGN(store_, FileBlockStore::Create(std::move(image)));
    ASSERT_OK_AND_ASSIGN(
        device_, VhostUserBlk::Create(vhost_user_link_.get(), &memory_,
                                      store_.get(), controller_.get(), {}));
    ASSERT_THAT(link_->SetDevice(0, device_.get()), IsOk());
  }

  absl::Status SendGuest(const TimeTravelMessage &message) {
    return WriteAll(time_travel_peer_, AsBytes(message));
  }

  std::string path_;
  std::unique_ptr<UnixVhostUserLink> vhost_user_link_;
  CombinedLink *link_ = nullptr;
  std::unique_ptr<TimeTravelController> controller_;
  MappedGuestMemory memory_;
  std::unique_ptr<FileBlockStore> store_;
  std::unique_ptr<VhostUserBlk> device_;
  FileDescriptor time_travel_peer_;
};

// The guest starts on the time-travel socket first: its messages are
// returned while nobody has connected to the device.
TEST_F(CombinedLinkAcceptTest, TimeTravelMessagesComeBeforeTheDeviceConnects) {
  TimeTravelMessage start = {.op = TimeTravelOp::kStart, .seq = 1, .time = 0};
  ASSERT_THAT(SendGuest(start), IsOk());
  ASSERT_OK_AND_ASSIGN(TimeTravelMessage received, link_->Receive());
  EXPECT_EQ(received, start);
  EXPECT_FALSE(vhost_user_link_->connected());
  EXPECT_NE(vhost_user_link_->listener(), nullptr);
}

// The connection made after that is accepted by Receive, and its first
// message is served before the next time-travel message is returned.
TEST_F(CombinedLinkAcceptTest, ALateConnectionIsAcceptedAndServed) {
  TimeTravelMessage update = {
      .op = TimeTravelOp::kUpdate, .seq = kUpdateSeq, .time = kUpdateTime};
  ASSERT_THAT(SendGuest(update), IsOk());
  ASSERT_OK_AND_ASSIGN(TimeTravelMessage first, link_->Receive());
  EXPECT_EQ(first, update);

  ASSERT_OK_AND_ASSIGN(FileDescriptor device_peer, ConnectUnix(path_));
  ASSERT_THAT(WriteAll(device_peer, VhostMessage(kVhostUserGetFeatures,
                                                 kVhostUserVersion, {})),
              IsOk());
  TimeTravelMessage request = {
      .op = TimeTravelOp::kRequest, .seq = kRequestSeq, .time = kRequestTime};
  ASSERT_THAT(SendGuest(request), IsOk());

  ASSERT_OK_AND_ASSIGN(TimeTravelMessage second, link_->Receive());
  EXPECT_EQ(second, request);
  EXPECT_TRUE(vhost_user_link_->connected());
  EXPECT_EQ(vhost_user_link_->listener(), nullptr);
  Bytes reply(kHeaderBytes + kIntegerPayloadBytes);
  ASSERT_THAT(ReadMessage(device_peer, reply), IsOk());
  EXPECT_EQ(Bytes(reply.begin(), reply.begin() + sizeof(std::uint32_t)),
            AsBytes(kVhostUserGetFeatures));
}

// A guest that never connects to the device (it has no virtio disk in use)
// ends the run cleanly at its close of the time-travel socket.
TEST_F(CombinedLinkAcceptTest, AGuestThatNeverConnectsEndsTheRunCleanly) {
  time_travel_peer_ = FileDescriptor();
  EXPECT_THAT(link_->Receive().status(),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(UnixVhostUserLinkListeningTest, RefusesMessagesBeforeTheGuestConnects) {
  std::string directory;
  ASSERT_OK_AND_ASSIGN(directory, MakeTempDirectory("/tmp", "accept"));
  ASSERT_OK_AND_ASSIGN(FileDescriptor listener,
                       ListenUnix(absl::StrCat(directory, "/s"), kBacklog));
  ASSERT_OK_AND_ASSIGN(auto link,
                       UnixVhostUserLink::CreateListening(std::move(listener)));
  EXPECT_THAT(link->ReceiveMessage().status(),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  EXPECT_THAT(link->Reply({}), StatusIs(absl::StatusCode::kFailedPrecondition));
}

TEST(UnixVhostUserLinkListeningTest, AcceptNeedsAListener) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSERT_OK_AND_ASSIGN(auto link,
                       UnixVhostUserLink::Create(std::move(pair.first)));
  EXPECT_THAT(link->AcceptConnection(),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  EXPECT_THAT(UnixVhostUserLink::CreateListening(FileDescriptor()).status(),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

}  // namespace
}  // namespace dcfs
