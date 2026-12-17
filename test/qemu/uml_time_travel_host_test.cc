// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of the host side of a time-travel=ext guest (row F1540, step 7c):
// the two listening sockets, the ready signal, the order of the guest's
// connections, and how a run ends. The guest is a peer written here on real
// AF_UNIX sockets; every wait is on a socket or a promise the test controls.
#include "test/qemu/uml_time_travel_host.h"

#include <sys/socket.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <future>
#include <string>
#include <utility>
#include <vector>

#include "absl/base/call_once.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/syscalls_extra.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/link_test_wire.h"
#include "test/qemu/socket_io.h"
#include "test/qemu/time_travel_message.h"
#include "test/qemu/vhost_user_blk_wire.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

constexpr std::size_t kHeaderBytes = 12;
constexpr std::size_t kMessageBytes = 16;
constexpr std::size_t kStartAckFds = 2;
constexpr std::uint64_t kEpoch = 1'700'000'000'000'000'000;
constexpr std::size_t kImageBytes = 4096;

class UmlTimeTravelHostTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(directory_, MakeTempDirectory("/tmp", "host"));
    options_ = {.time_travel_socket = absl::StrCat(directory_, "/tt.sock"),
                .disks = {MakeDisk(0)},
                .epoch_ns = kEpoch};
    ASSERT_THAT(
        WriteStringToFile(options_.disks[0].image, std::string(kImageBytes, 0)),
        IsOk());
    ASSERT_OK_AND_ASSIGN(auto channel,
                         syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    abandon_ = std::move(channel.first);
    runner_end_ = std::move(channel.second);
  }

  UmlTimeTravelHostDisk MakeDisk(int index) const {
    return {
        .vhost_user_socket = absl::StrCat(directory_, "/vu", index, ".sock"),
        .image = absl::StrCat(directory_, "/disk", index, ".img")};
  }

  // Runs the host on its own thread; its end is the future's value.
  void Start() {
    ready_ = std::promise<void>();
    std::future<void> ready = ready_.get_future();
    done_ = std::async(std::launch::async, [this] {
      absl::StatusOr<UmlTimeTravelHostEnd> end = RunUmlTimeTravelHost(
          options_, abandon_, [this] { return SignalReady(); });
      // A host that ended before it was ready (a refused option) ends the
      // wait too: the test then reads its status, not a timeout.
      MarkReady();
      return end;
    });
    // Either the host is ready, or it ended without being (a bad option).
    ready.wait();
  }

  // Once: by the host when it is ready, or by its thread when it ends.
  void MarkReady() {
    absl::call_once(ready_once_, [this] { ready_.set_value(); });
  }
  absl::Status SignalReady() {
    MarkReady();
    return absl::OkStatus();
  }

  std::string directory_;
  UmlTimeTravelHostOptions options_;
  FileDescriptor abandon_;
  FileDescriptor runner_end_;
  std::promise<void> ready_;
  absl::once_flag ready_once_;
  std::future<absl::StatusOr<UmlTimeTravelHostEnd>> done_;
};

// Both sockets exist once the ready signal is given, so the guest, which the
// runner starts after it, is never refused. The guest starts on the
// time-travel socket and connects to the device after that.
TEST_F(UmlTimeTravelHostTest, ServesTheGuestsConnectionsInItsOrderAndEndsOk) {
  Start();
  ASSERT_OK_AND_ASSIGN(FileDescriptor time_travel,
                       ConnectUnix(options_.time_travel_socket));
  ASSERT_THAT(WriteAll(time_travel,
                       AsBytes(TimeTravelMessage{
                           .op = TimeTravelOp::kStart, .seq = 1, .time = 0})),
              IsOk());
  Bytes start_ack(kMessageBytes);
  ASSERT_OK_AND_ASSIGN(ReceivedMessage ack,
                       Recvmsg(time_travel, start_ack, kStartAckFds));
  EXPECT_EQ(ack.size, kMessageBytes);

  ASSERT_OK_AND_ASSIGN(FileDescriptor device,
                       ConnectUnix(options_.disks[0].vhost_user_socket));
  ASSERT_THAT(WriteAll(device, VhostMessage(kVhostUserGetFeatures,
                                            kVhostUserVersion, {})),
              IsOk());
  Bytes reply(kHeaderBytes + kIntegerPayloadBytes);
  ASSERT_THAT(ReadMessage(device, reply), IsOk());

  // A guest that exits closes both with nothing in flight: a clean run.
  device = FileDescriptor();
  time_travel = FileDescriptor();
  EXPECT_THAT(done_.get(), IsOk());
}

// A guest that never uses the disk still ends the run cleanly.
TEST_F(UmlTimeTravelHostTest, AGuestThatNeverConnectsToTheDeviceEndsOk) {
  Start();
  ASSERT_OK_AND_ASSIGN(FileDescriptor time_travel,
                       ConnectUnix(options_.time_travel_socket));
  time_travel = FileDescriptor();
  EXPECT_THAT(done_.get(), IsOk());
}

// The runner closing its end (the guest died before it connected) ends the
// host with an error, not a wait for ever.
TEST_F(UmlTimeTravelHostTest,
       TheRunnerGoingAwayBeforeTheGuestConnectsIsAnError) {
  Start();
  runner_end_ = FileDescriptor();
  EXPECT_THAT(done_.get(), StatusIs(absl::StatusCode::kFailedPrecondition,
                                    testing::HasSubstr("before the guest")));
}

// An image that cannot be opened is reported before any socket exists, and
// the ready signal is not given.
TEST_F(UmlTimeTravelHostTest, AnImageThatIsNotThereIsReportedBeforeReady) {
  options_.disks[0].image = absl::StrCat(directory_, "/missing.img");
  // Were ready called, its error would be the status.
  EXPECT_THAT(RunUmlTimeTravelHost(
                  options_, abandon_,
                  [] { return absl::InternalError("ready was called"); }),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(ConnectUnix(options_.time_travel_socket).status(),
              StatusIs(absl::StatusCode::kNotFound));
}

// The command line's two lists are one disk each, by position.
TEST(PairUmlTimeTravelHostDisksTest, PairsTheSocketsWithTheImagesByPosition) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<UmlTimeTravelHostDisk> disks,
      PairUmlTimeTravelHostDisks({"a.sock", "b.sock"}, {"a.img", "b.img"}));
  ASSERT_EQ(disks.size(), 2);
  EXPECT_EQ(disks[0].vhost_user_socket, "a.sock");
  EXPECT_EQ(disks[0].image, "a.img");
  EXPECT_EQ(disks[1].vhost_user_socket, "b.sock");
  EXPECT_EQ(disks[1].image, "b.img");
}

TEST(PairUmlTimeTravelHostDisksTest, RefusesListsOfUnequalLength) {
  EXPECT_THAT(
      PairUmlTimeTravelHostDisks({"a.sock", "b.sock"}, {"a.img"}).status(),
      StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(PairUmlTimeTravelHostDisksTest, RefusesNoDisks) {
  EXPECT_THAT(PairUmlTimeTravelHostDisks({}, {}).status(),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

// `--vu=a,,b` is an empty path, which would be listened on as "".
TEST(PairUmlTimeTravelHostDisksTest, RefusesAnEmptyElement) {
  EXPECT_THAT(
      PairUmlTimeTravelHostDisks({"a.sock", ""}, {"a.img", "b.img"}).status(),
      StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(
      PairUmlTimeTravelHostDisks({"a.sock", "b.sock"}, {"a.img", ""}).status(),
      StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(PairUmlTimeTravelHostDisksTest, RefusesARepeatedSocket) {
  EXPECT_THAT(
      PairUmlTimeTravelHostDisks({"a.sock", "a.sock"}, {"a.img", "b.img"})
          .status(),
      StatusIs(absl::StatusCode::kInvalidArgument,
               testing::HasSubstr("a.sock")));
}

// Two writable stores on one file would be two disks that alias.
TEST(PairUmlTimeTravelHostDisksTest, RefusesARepeatedImage) {
  EXPECT_THAT(
      PairUmlTimeTravelHostDisks({"a.sock", "b.sock"}, {"a.img", "a.img"})
          .status(),
      StatusIs(absl::StatusCode::kInvalidArgument,
               testing::HasSubstr("a.img")));
}

TEST_F(UmlTimeTravelHostTest, AHostWithNoDiskIsRefused) {
  options_.disks.clear();
  EXPECT_THAT(RunUmlTimeTravelHost(
                  options_, abandon_,
                  [] { return absl::InternalError("ready was called"); }),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

// The second disk's image is as much a reason to refuse as the first's.
TEST_F(UmlTimeTravelHostTest, ASecondImageThatIsNotThereIsReportedBeforeReady) {
  options_.disks.push_back(MakeDisk(1));
  EXPECT_THAT(RunUmlTimeTravelHost(
                  options_, abandon_,
                  [] { return absl::InternalError("ready was called"); }),
              StatusIs(absl::StatusCode::kNotFound));
}

// Each disk is its own socket, served by its own device on its own image,
// and the guest may connect to them in any order.
TEST_F(UmlTimeTravelHostTest, TwoDisksAreEachServedOnTheirOwnSocket) {
  options_.disks.push_back(MakeDisk(1));
  ASSERT_THAT(
      WriteStringToFile(options_.disks[1].image, std::string(kImageBytes, 0)),
      IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(FileDescriptor time_travel,
                       ConnectUnix(options_.time_travel_socket));
  ASSERT_OK_AND_ASSIGN(FileDescriptor second,
                       ConnectUnix(options_.disks[1].vhost_user_socket));
  ASSERT_OK_AND_ASSIGN(FileDescriptor first,
                       ConnectUnix(options_.disks[0].vhost_user_socket));
  for (const FileDescriptor *device : {&first, &second}) {
    ASSERT_THAT(WriteAll(*device, VhostMessage(kVhostUserGetFeatures,
                                               kVhostUserVersion, {})),
                IsOk());
    Bytes reply(kHeaderBytes + kIntegerPayloadBytes);
    ASSERT_THAT(ReadMessage(*device, reply), IsOk());
  }
  first = FileDescriptor();
  second = FileDescriptor();
  time_travel = FileDescriptor();
  EXPECT_THAT(done_.get(), IsOk());
}

TEST_F(UmlTimeTravelHostTest, AFailedReadySignalEndsTheHost) {
  EXPECT_THAT(RunUmlTimeTravelHost(
                  options_, abandon_,
                  [] { return absl::InternalError("nobody to tell"); }),
              StatusIs(absl::StatusCode::kInternal, "nobody to tell"));
}

// --- A guest that ends badly -------------------------------------------

constexpr std::uint32_t kSetOwner = 3;
constexpr std::uint32_t kQueueSize = 16;
constexpr std::size_t kPageBytes = 4096;
// The guest's one page of memory, at this guest address: the descriptor
// table, the avail and used rings, a flush request and its status byte.
constexpr std::uint64_t kGuest = 0x100000;
constexpr std::uint64_t kNowhere = 0x40000000;
constexpr std::uint64_t kAvailAt = 0x200;
constexpr std::uint64_t kUsedAt = 0x400;
constexpr std::uint64_t kRequestAt = 0x800;
constexpr std::uint64_t kStatusAt = 0x810;
// A two-sector write to sectors kWriteSector and the next: descriptors
// kWriteHead and the two after it, its header, status and data at these
// addresses.
constexpr std::uint16_t kWriteHead = 2;
constexpr std::uint16_t kWriteChain = 3;
constexpr std::uint64_t kWriteAt = 0x820;
constexpr std::uint64_t kWriteStatusAt = 0x830;
constexpr std::uint64_t kWriteDataAt = 0xa00;
constexpr std::uint32_t kSectorBytes = 512;
constexpr std::uint64_t kWriteSector = 1;
constexpr std::uint32_t kWriteBytes = 2 * kSectorBytes;
constexpr std::uint32_t kOutType = 1;
constexpr std::byte kWritten{0x5a};
constexpr std::size_t kBlkHeaderSectorAt = 8;
constexpr std::uint64_t kDescBytes = 16;
constexpr std::uint64_t kDescLenAt = 8;
constexpr std::uint64_t kDescFlagsAt = 12;
constexpr std::uint64_t kDescNextAt = 14;
constexpr std::uint16_t kDescNext = 1;
constexpr std::uint16_t kDescWrite = 2;
constexpr std::uint32_t kBlkHeaderBytes = 16;
constexpr std::uint32_t kFlushType = 4;
constexpr std::uint64_t kProtocolFeatures =
    (std::uint64_t{1} << 3) | (std::uint64_t{1} << 5) |
    (std::uint64_t{1} << 9) | (std::uint64_t{1} << 14);

template <typename T>
void Put(Bytes &page, std::uint64_t at, T value) {
  std::memcpy(page.data() + at, &value, sizeof value);
}

Bytes State(std::uint32_t index, std::uint32_t num) {
  return Concat(AsBytes(index), AsBytes(num));
}

// What virtio_uml sends at probe, up to enabling the ring, from a guest whose
// memory holds a flush request. The used ring is at `used`.
class DeviceGuest {
 public:
  absl::Status Connect(const std::string &path) {
    ASSIGN_OR_RETURN(device_, ConnectUnix(path));
    ASSIGN_OR_RETURN(memory_, MemfdCreate("guest", 0));
    RETURN_IF_ERROR(BackingFtruncate(memory_, kPageBytes));
    Bytes page(kPageBytes);
    Put<std::uint64_t>(page, 0, kGuest + kRequestAt);
    Put<std::uint32_t>(page, kDescLenAt, kBlkHeaderBytes);
    Put<std::uint16_t>(page, kDescFlagsAt, kDescNext);
    Put<std::uint16_t>(page, kDescNextAt, 1);
    Put<std::uint64_t>(page, kDescBytes, kGuest + kStatusAt);
    Put<std::uint32_t>(page, kDescBytes + kDescLenAt, 1);
    Put<std::uint16_t>(page, kDescBytes + kDescFlagsAt, kDescWrite);
    Put<std::uint16_t>(page, kAvailAt + kRingIdxOffset, 1);
    Put<std::uint32_t>(page, kRequestAt, kFlushType);
    // The write's chain: header, data, status.
    struct Descriptor {
      std::uint64_t addr;
      std::uint32_t len;
      std::uint16_t flags;
    };
    std::array<Descriptor, kWriteChain> chain = {
        {{.addr = kWriteAt, .len = kBlkHeaderBytes, .flags = kDescNext},
         {.addr = kWriteDataAt, .len = kWriteBytes, .flags = kDescNext},
         {.addr = kWriteStatusAt, .len = 1, .flags = kDescWrite}}};
    for (std::uint16_t i = 0; i < kWriteChain; ++i) {
      std::uint64_t at = kDescBytes * (kWriteHead + i);
      Put<std::uint64_t>(page, at, kGuest + chain.at(i).addr);
      Put<std::uint32_t>(page, at + kDescLenAt, chain.at(i).len);
      Put<std::uint16_t>(page, at + kDescFlagsAt, chain.at(i).flags);
      Put<std::uint16_t>(page, at + kDescNextAt,
                         static_cast<std::uint16_t>(kWriteHead + i + 1));
    }
    Put<std::uint32_t>(page, kWriteAt, kOutType);
    Put<std::uint64_t>(page, kWriteAt + kBlkHeaderSectorAt, kWriteSector);
    for (std::size_t i = 0; i < kWriteBytes; ++i) {
      page[kWriteDataAt + i] = kWritten;
    }
    return BackingPwrite(memory_, page.data(), page.size(), 0).status();
  }

  // Puts the heads on the avail ring from its start, its index after them.
  absl::Status Publish(const std::vector<std::uint16_t> &heads) {
    Bytes ring = Concat(AsBytes<std::uint16_t>(0),
                        AsBytes(static_cast<std::uint16_t>(heads.size())));
    for (std::uint16_t head : heads) {
      ring = Concat(std::move(ring), AsBytes(head));
    }
    return BackingPwrite(memory_, ring.data(), ring.size(), kAvailAt).status();
  }

  // Reads the device's call and answers it, as vhost_user_reply does.
  absl::Status AnswerCall() {
    Bytes call(kHeaderBytes + kVringStateBytes);
    RETURN_IF_ERROR(ReadMessage(backend_, call));
    return WriteAll(backend_,
                    VhostMessage(kVhostUserSlaveVringCall,
                                 kVhostUserVersion | kVhostUserFlagReply,
                                 AsBytes<std::uint64_t>(0)));
  }

  // What virtio_uml sends from the start of the probe to SET_VRING_ADDR.
  absl::Status SetUpRing(std::uint64_t used) {
    ASSIGN_OR_RETURN(auto channel,
                     syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    backend_ = std::move(channel.second);
    RETURN_IF_ERROR(
        Send(kVhostUserSetProtocolFeatures, AsBytes(kProtocolFeatures)));
    RETURN_IF_ERROR(Send(kSetOwner, {}));
    RETURN_IF_ERROR(SendWithFd(kVhostUserSetSlaveReqFd, {}, channel.first));
    // One region: guest address, size, user address, offset into the memfd.
    Bytes table = Concat(AsBytes<std::uint32_t>(1), AsBytes<std::uint32_t>(0));
    for (std::uint64_t word :
         {kGuest, std::uint64_t{kPageBytes}, kGuest, std::uint64_t{0}}) {
      table = Concat(std::move(table), AsBytes(word));
    }
    RETURN_IF_ERROR(SendWithFd(kVhostUserSetMemTable, table, memory_));
    RETURN_IF_ERROR(Send(kVhostUserSetVringNum, State(0, kQueueSize)));
    RETURN_IF_ERROR(Send(kVhostUserSetVringBase, State(0, 0)));
    Bytes addresses =
        Concat(AsBytes<std::uint32_t>(0), AsBytes<std::uint32_t>(0));
    // desc, used, avail, log.
    for (std::uint64_t word :
         {kGuest, used, kGuest + kAvailAt, std::uint64_t{0}}) {
      addresses = Concat(std::move(addresses), AsBytes(word));
    }
    return Send(kVhostUserSetVringAddr, addresses);
  }

  // After SetUpRing with a ring in memory: a host that refused the ring has
  // closed the connection, so a test of that sends nothing more.
  absl::Status Enable() { return Send(kVhostUserSetVringEnable, State(0, 1)); }

  absl::Status Kick() { return Send(kVhostUserVringKick, State(0, 0)); }

  // The kick, asking for the reply that says the host has queued the request.
  absl::Status KickAndAwaitReply() {
    RETURN_IF_ERROR(WriteAll(
        device_, VhostMessage(kVhostUserVringKick,
                              kVhostUserVersion | kVhostUserFlagNeedReply,
                              State(0, 0))));
    Bytes reply(kHeaderBytes + kIntegerPayloadBytes);
    return ReadMessage(device_, reply);
  }

 private:
  absl::Status Send(std::uint32_t request, const Bytes &payload) {
    return WriteAll(device_, VhostMessage(request, kVhostUserVersion, payload));
  }
  absl::Status SendWithFd(std::uint32_t request, const Bytes &payload,
                          const FileDescriptor &fd) {
    std::array<const FileDescriptor *, 1> fds = {&fd};
    return Sendmsg(device_, VhostMessage(request, kVhostUserVersion, payload),
                   fds)
        .status();
  }

  FileDescriptor device_;
  FileDescriptor memory_;
  FileDescriptor backend_;
};

// A guest whose ring is outside its memory broke the protocol: that is a
// failure of the run, whatever the end of the time-travel socket would be.
TEST_F(UmlTimeTravelHostTest, ARingOutsideTheGuestsMemoryFailsTheRun) {
  Start();
  ASSERT_OK_AND_ASSIGN(FileDescriptor time_travel,
                       ConnectUnix(options_.time_travel_socket));
  DeviceGuest guest;
  ASSERT_THAT(guest.Connect(options_.disks[0].vhost_user_socket), IsOk());
  ASSERT_THAT(guest.SetUpRing(kNowhere), IsOk());
  EXPECT_THAT(done_.get(), StatusIs(absl::StatusCode::kInvalidArgument));
}

// The same guest with a sound ring, and a request kicked that the device has
// not completed, closes the time-travel socket: it left I/O unfinished.
TEST_F(UmlTimeTravelHostTest, TheGuestEndingWithIoInFlightIsDataLoss) {
  Start();
  ASSERT_OK_AND_ASSIGN(FileDescriptor time_travel,
                       ConnectUnix(options_.time_travel_socket));
  DeviceGuest guest;
  ASSERT_THAT(guest.Connect(options_.disks[0].vhost_user_socket), IsOk());
  ASSERT_THAT(guest.SetUpRing(kGuest + kUsedAt), IsOk());
  ASSERT_THAT(guest.Enable(), IsOk());
  ASSERT_THAT(guest.Kick(), IsOk());
  time_travel = FileDescriptor();
  EXPECT_THAT(done_.get(), StatusIs(absl::StatusCode::kDataLoss));
}

// A rule whose first request never comes holds the request back for good: the
// guest ending is a loss of I/O, and the failure names the rule.
TEST_F(UmlTimeTravelHostTest, ARuleThatNeverHeldIsNamedInTheFailureOfTheRun) {
  options_.schedule = "order 5 before 0";
  Start();
  ASSERT_OK_AND_ASSIGN(FileDescriptor time_travel,
                       ConnectUnix(options_.time_travel_socket));
  DeviceGuest guest;
  ASSERT_THAT(guest.Connect(options_.disks[0].vhost_user_socket), IsOk());
  ASSERT_THAT(guest.SetUpRing(kGuest + kUsedAt), IsOk());
  ASSERT_THAT(guest.Enable(), IsOk());
  ASSERT_THAT(guest.Kick(), IsOk());
  time_travel = FileDescriptor();
  EXPECT_THAT(
      done_.get(),
      StatusIs(absl::StatusCode::kDataLoss,
               testing::HasSubstr("request 0 waits for request 5, which was "
                                  "never submitted")));
}

// A host told to stop while a request waits for a rule says which rule: that
// is all a guest blocked on it leaves to read.
TEST_F(UmlTimeTravelHostTest, ARequestHeldForARuleIsNamedInTheStopReport) {
  options_.schedule = "order 5 before 0";
  ASSERT_OK_AND_ASSIGN(auto stop,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSERT_OK_AND_ASSIGN(auto report,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  options_.terminate = &stop.second;
  options_.report = &report.second;
  Start();
  ASSERT_OK_AND_ASSIGN(FileDescriptor time_travel,
                       ConnectUnix(options_.time_travel_socket));
  DeviceGuest guest;
  ASSERT_THAT(guest.Connect(options_.disks[0].vhost_user_socket), IsOk());
  ASSERT_THAT(guest.SetUpRing(kGuest + kUsedAt), IsOk());
  ASSERT_THAT(guest.Enable(), IsOk());
  // The reply says the request is queued, before the host is told to stop.
  ASSERT_THAT(guest.KickAndAwaitReply(), IsOk());
  ASSERT_THAT(WriteAll(stop.first, Bytes(1)), IsOk());
  EXPECT_THAT(done_.get(), StatusIs(absl::StatusCode::kCancelled));
  report.second = FileDescriptor();
  ASSERT_OK_AND_ASSIGN(std::string text, ReadAllFromBacking(report.first));
  EXPECT_THAT(text, testing::HasSubstr("disk 0: 1 requests in flight"));
  EXPECT_THAT(text, testing::HasSubstr("request 0 waits for request 5, which "
                                       "was never submitted"));
}

// Rules that can never hold are refused before any socket exists.
TEST_F(UmlTimeTravelHostTest, ARuleThatCanNeverHoldIsRefusedBeforeReady) {
  options_.schedule = "order 1 before 2\norder 2 before 1";
  EXPECT_THAT(RunUmlTimeTravelHost(
                  options_, abandon_,
                  [] { return absl::InternalError("ready was called"); }),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       testing::HasSubstr("cycle")));
  EXPECT_THAT(ConnectUnix(options_.time_travel_socket).status(),
              StatusIs(absl::StatusCode::kNotFound));
}

// --- A power cut --------------------------------------------------------

class UmlTimeTravelHostCutTest : public UmlTimeTravelHostTest {
 protected:
  absl::StatusOr<TimeTravelMessage> ReadHost() {
    Bytes wire(kMessageBytes);
    RETURN_IF_ERROR(ReadMessage(time_travel_, wire));
    TimeTravelMessage message = {};
    std::memcpy(&message, wire.data(), wire.size());
    return message;
  }
  void Say(TimeTravelOp op, std::uint32_t seq, std::uint64_t time) {
    TimeTravelMessage message = {.op = op, .seq = seq, .time = time};
    ASSERT_THAT(WriteAll(time_travel_, AsBytes(message)), IsOk());
  }

  // A guest whose write (request 0, `disk 0 write 0`) completes, and which
  // then submits a flush (request 1): the time-travel steps of
  // CombinedLinkDisksTest's KickBothAndSleep, with one disk.
  void WriteThenSubmitAFlush() {
    constexpr std::uint64_t kSleepUntil = 1000;
    ASSERT_OK_AND_ASSIGN(time_travel_,
                         ConnectUnix(options_.time_travel_socket));
    ASSERT_NO_FATAL_FAILURE(Say(TimeTravelOp::kStart, 1, 0));
    Bytes start_ack(kMessageBytes);
    ASSERT_THAT(Recvmsg(time_travel_, start_ack, kStartAckFds).status(),
                IsOk());
    ASSERT_THAT(guest_.Connect(options_.disks[0].vhost_user_socket), IsOk());
    ASSERT_THAT(guest_.SetUpRing(kGuest + kUsedAt), IsOk());
    ASSERT_THAT(guest_.Enable(), IsOk());
    ASSERT_THAT(guest_.Publish({kWriteHead}), IsOk());
    ASSERT_THAT(guest_.Kick(), IsOk());
    ASSERT_NO_FATAL_FAILURE(Say(TimeTravelOp::kRequest, 2, kSleepUntil));
    ASSERT_THAT(ReadHost(), IsOk());
    ASSERT_NO_FATAL_FAILURE(Say(TimeTravelOp::kWait, 3, 0));
    ASSERT_THAT(ReadHost(), IsOk());
    // The write completes at once (no latency): the call, then the RUN.
    ASSERT_NO_FATAL_FAILURE(Say(TimeTravelOp::kGet, 4, 0));
    ASSERT_THAT(ReadHost(), IsOk());
    ASSERT_THAT(guest_.AnswerCall(), IsOk());
    ASSERT_OK_AND_ASSIGN(TimeTravelMessage run, ReadHost());
    ASSERT_EQ(run.op, TimeTravelOp::kRun);
    ASSERT_THAT(guest_.Publish({kWriteHead, 0}), IsOk());
    ASSERT_THAT(guest_.Kick(), IsOk());
  }

  // Sector `sector` of disk `disk`'s image on disk.
  Bytes ImageSector(std::size_t disk, std::uint64_t sector) {
    absl::StatusOr<std::string> image =
        ReadFileToString(options_.disks[disk].image);
    EXPECT_THAT(image, IsOk());
    if (!image.ok() || image->size() < kImageBytes) return {};
    Bytes bytes(kSectorBytes);
    std::memcpy(bytes.data(), image->data() + (sector * kSectorBytes),
                kSectorBytes);
    return bytes;
  }

  // A guest on `disk` whose write is submitted, and stays in flight.
  void SubmitAWrite(DeviceGuest &guest, std::size_t disk) {
    ASSERT_THAT(guest.Connect(options_.disks[disk].vhost_user_socket), IsOk());
    ASSERT_THAT(guest.SetUpRing(kGuest + kUsedAt), IsOk());
    ASSERT_THAT(guest.Enable(), IsOk());
    ASSERT_THAT(guest.Publish({kWriteHead}), IsOk());
    ASSERT_THAT(guest.KickAndAwaitReply(), IsOk());
  }

  FileDescriptor time_travel_;
  DeviceGuest guest_;
};

// The power fails as the flush is submitted, and the write is kept: the
// image holds it, the run ends as cut, and the report names the rule.
TEST_F(UmlTimeTravelHostCutTest, ACutKeepsTheKeptWriteAndEndsAsCut) {
  options_.schedule = "cut at 1 keep {disk 0 write 0}";
  ASSERT_OK_AND_ASSIGN(auto report,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  options_.report = &report.second;
  Start();
  ASSERT_NO_FATAL_FAILURE(WriteThenSubmitAFlush());
  EXPECT_THAT(done_.get(), IsOkAndHolds(UmlTimeTravelHostEnd::kCut));
  EXPECT_EQ(ImageSector(0, kWriteSector), Bytes(kSectorBytes, kWritten));
  report.second = FileDescriptor();
  ASSERT_OK_AND_ASSIGN(std::string text, ReadAllFromBacking(report.first));
  EXPECT_THAT(text, testing::HasSubstr("power cut as scheduled: cut at 1 "
                                       "keep {disk 0 write 0}"));
}

// The same with nothing kept: the write the guest saw complete is lost.
TEST_F(UmlTimeTravelHostCutTest, ACutWithNothingKeptLosesTheWrite) {
  options_.schedule = "cut at 1 keep {}";
  Start();
  ASSERT_NO_FATAL_FAILURE(WriteThenSubmitAFlush());
  EXPECT_THAT(done_.get(), IsOkAndHolds(UmlTimeTravelHostEnd::kCut));
  EXPECT_EQ(ImageSector(0, kWriteSector), Bytes(kSectorBytes));
}

// A write still in flight at the cut may have reached the media, torn: the
// device copies its data from the guest's memory at the cut, one outcome a
// real device allows (VhostUserBlk::TakeWritesInFlight). The rule holds the
// write back past the cut.
TEST_F(UmlTimeTravelHostCutTest, AWriteInFlightAtTheCutIsKeptTorn) {
  options_.schedule =
      "order 1 before 0; cut at 1 keep {disk 0 write 0 sectors 1}";
  Start();
  ASSERT_OK_AND_ASSIGN(time_travel_, ConnectUnix(options_.time_travel_socket));
  ASSERT_NO_FATAL_FAILURE(SubmitAWrite(guest_, 0));
  ASSERT_THAT(guest_.Publish({kWriteHead, 0}), IsOk());
  ASSERT_THAT(guest_.Kick(), IsOk());
  EXPECT_THAT(done_.get(), IsOkAndHolds(UmlTimeTravelHostEnd::kCut));
  EXPECT_EQ(ImageSector(0, kWriteSector), Bytes(kSectorBytes));
  EXPECT_EQ(ImageSector(0, kWriteSector + 1), Bytes(kSectorBytes, kWritten));
}

// A keep-set refused on one disk leaves every image as it was, the other
// disk's included: each disk's set is checked before any image is written.
TEST_F(UmlTimeTravelHostCutTest, ARefusedKeepSetLeavesEveryImageUntouched) {
  options_.disks.push_back(MakeDisk(1));
  ASSERT_THAT(
      WriteStringToFile(options_.disks[1].image, std::string(kImageBytes, 0)),
      IsOk());
  options_.schedule =
      "order 2 before 0; order 2 before 1; cut at 2 keep {disk 0 write 0, "
      "disk 1 write 0 sectors 2}";
  Start();
  ASSERT_OK_AND_ASSIGN(time_travel_, ConnectUnix(options_.time_travel_socket));
  ASSERT_NO_FATAL_FAILURE(SubmitAWrite(guest_, 0));
  DeviceGuest second;
  ASSERT_NO_FATAL_FAILURE(SubmitAWrite(second, 1));
  ASSERT_THAT(guest_.Publish({kWriteHead, 0}), IsOk());
  ASSERT_THAT(guest_.Kick(), IsOk());
  EXPECT_THAT(done_.get(), StatusIs(absl::StatusCode::kInvalidArgument,
                                    testing::HasSubstr("disk 1 write 0")));
  EXPECT_EQ(ImageSector(0, kWriteSector), Bytes(kSectorBytes));
  EXPECT_EQ(ImageSector(0, kWriteSector + 1), Bytes(kSectorBytes));
}

// With no cut, the end of the run persists every write, flushed or not, as
// an image written through did.
TEST_F(UmlTimeTravelHostCutTest, WithNoCutTheEndOfTheRunPersistsEveryWrite) {
  Start();
  ASSERT_NO_FATAL_FAILURE(WriteThenSubmitAFlush());
  // The guest exits with the flush in flight: data loss, but the write it
  // saw complete is on the image.
  time_travel_ = FileDescriptor();
  EXPECT_THAT(done_.get(), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_EQ(ImageSector(0, kWriteSector), Bytes(kSectorBytes, kWritten));
}

// A kept write that never completed cannot be kept: the run fails, naming it.
TEST_F(UmlTimeTravelHostCutTest, AKeptWriteThatNeverCompletedFailsTheRun) {
  options_.schedule = "cut at 1 keep {disk 0 write 1}";
  Start();
  ASSERT_NO_FATAL_FAILURE(WriteThenSubmitAFlush());
  EXPECT_THAT(done_.get(), StatusIs(absl::StatusCode::kFailedPrecondition,
                                    testing::HasSubstr("disk 0 write 1")));
}

// A run that ends before its cut fails, naming the rule.
TEST_F(UmlTimeTravelHostCutTest, ARunThatEndsBeforeItsCutFails) {
  options_.schedule = "cut at 5 keep {}";
  Start();
  ASSERT_OK_AND_ASSIGN(FileDescriptor time_travel,
                       ConnectUnix(options_.time_travel_socket));
  time_travel = FileDescriptor();
  EXPECT_THAT(done_.get(),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       testing::HasSubstr("cut at request 5 was never "
                                          "reached")));
}

// The same on the second disk, while the first is idle.
TEST_F(UmlTimeTravelHostTest,
       TheGuestEndingWithIoInFlightOnASecondDiskIsDataLoss) {
  options_.disks.push_back(MakeDisk(1));
  ASSERT_THAT(
      WriteStringToFile(options_.disks[1].image, std::string(kImageBytes, 0)),
      IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(FileDescriptor time_travel,
                       ConnectUnix(options_.time_travel_socket));
  ASSERT_OK_AND_ASSIGN(FileDescriptor idle,
                       ConnectUnix(options_.disks[0].vhost_user_socket));
  DeviceGuest guest;
  ASSERT_THAT(guest.Connect(options_.disks[1].vhost_user_socket), IsOk());
  ASSERT_THAT(guest.SetUpRing(kGuest + kUsedAt), IsOk());
  ASSERT_THAT(guest.Enable(), IsOk());
  ASSERT_THAT(guest.Kick(), IsOk());
  time_travel = FileDescriptor();
  EXPECT_THAT(done_.get(), StatusIs(absl::StatusCode::kDataLoss));
}

}  // namespace
}  // namespace dcfs
