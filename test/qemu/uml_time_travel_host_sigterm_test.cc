// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of what uml_time_travel_host says when it is killed (row F1540):
// Bazel sends SIGTERM to a test that times out, and a guest that hung leaves
// nothing else to say where it and the controller stopped. The program is the
// real one, started as uml_runner starts it, with a guest written here on real
// sockets; every wait is on a socket or on the program's end.
#include <fcntl.h>
// SIGTERM: misc-include-cleaner attributes it to this C header
// (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro is defined here.
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/environment_of_this_process.h"
#include "test/qemu/link_test_wire.h"
#include "test/qemu/socket_io.h"
#include "test/qemu/time_travel_message.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAre;

constexpr std::size_t kMessageBytes = 16;
constexpr std::size_t kStartAckFds = 2;
constexpr std::size_t kImageBytes = 4096;
constexpr mode_t kFileMode = 0600;
// The host's standard input, output and error.
constexpr int kHostStdin = 0;
constexpr int kHostStdout = 1;
constexpr int kHostStderr = 2;
// The guest's messages: its REQUEST, WAIT and GET take seq 2, 3 and 4 (START
// is 1); it asks for virtual time 100 ns.
constexpr std::uint32_t kRequestSeq = 2;
constexpr std::uint32_t kWaitSeq = 3;
constexpr std::uint32_t kGetSeq = 4;
constexpr std::uint64_t kRequestedNs = 100;
// What the host exits with once it has reported: not 0, which is a clean run.
constexpr int kStoppedExitStatus = 1;
constexpr char kPrefix[] = "uml_time_travel_host: ";

class HostSigtermTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(directory_, MakeTempDirectory("/tmp", "sigterm"));
    time_travel_socket_ = absl::StrCat(directory_, "/tt.sock");
    image_ = absl::StrCat(directory_, "/disk.img");
    ASSERT_THAT(WriteStringToFile(image_, std::string(kImageBytes, 0)), IsOk());
  }

  // Starts the host as the runner does (one socket for standard input and
  // output, standard error to a file) and waits for its READY.
  void StartHost() {
    // Bazel's `env` names the program by its path in the runfiles, which is
    // the working directory.
    ASSERT_OK_AND_ASSIGN(std::string program,
                         EnvironmentValueOfThisProcess("UML_TIME_TRAVEL_HOST"));
    ASSERT_FALSE(program.empty());
    ASSERT_OK_AND_ASSIGN(std::string here, syscalls::getcwd());
    ASSERT_OK_AND_ASSIGN(auto ends,
                         syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    runner_end_ = std::move(ends.first);
    std::vector<std::string> argv = {
        absl::StrCat(here, "/", program),
        absl::StrCat("--tt=", time_travel_socket_),
        absl::StrCat("--vu=", directory_, "/vu.sock"),
        absl::StrCat("--image=", image_)};
    {
      FileDescriptor host_end = std::move(ends.second);
      int number = DescriptorNumbers(std::span(&host_end, 1)).front();
      std::vector<syscalls::SpawnAction> actions = {
          syscalls::SpawnAction::Dup2(number, kHostStdin),
          syscalls::SpawnAction::Dup2(number, kHostStdout),
          syscalls::SpawnAction::Open(kHostStderr, ErrorPath(),
                                      O_WRONLY | O_CREAT | O_TRUNC, kFileMode)};
      ASSERT_OK_AND_ASSIGN(pid_,
                           syscalls::posix_spawn(argv[0], actions, argv,
                                                 std::vector<std::string>()));
    }
    ASSERT_OK_AND_ASSIGN(std::string said, ReadAllFromBacking(runner_end_));
    ASSERT_EQ(said, "READY\n");
  }

  // Sends SIGTERM and waits for the host to end: its wait status.
  int TerminateHost() const {
    absl::StatusOr<FileDescriptor> pidfd = syscalls::pidfd_open(pid_);
    EXPECT_THAT(pidfd.status(), IsOk());
    EXPECT_THAT(syscalls::pidfd_send_signal(*pidfd, SIGTERM), IsOk());
    int status = 0;
    EXPECT_THAT(syscalls::waitpid(pid_, &status, 0).status(), IsOk());
    return status;
  }

  std::string ErrorPath() const {
    return absl::StrCat(directory_, "/host.err");
  }

  void Send(const TimeTravelMessage &message) {
    ASSERT_THAT(WriteAll(guest_, AsBytes(message)), IsOk());
  }
  TimeTravelMessage Receive() {
    Bytes bytes(kMessageBytes);
    EXPECT_THAT(ReadMessage(guest_, bytes), IsOk());
    static_assert(kMessageBytes == sizeof(TimeTravelMessage));
    std::array<std::byte, sizeof(TimeTravelMessage)> raw = {};
    std::ranges::copy(bytes, raw.begin());
    return std::bit_cast<TimeTravelMessage>(raw);
  }

  std::string directory_;
  std::string time_travel_socket_;
  std::string image_;
  FileDescriptor runner_end_;
  FileDescriptor guest_;
  pid_t pid_ = -1;
};

// The guest starts, idles to 100 ns and ACKs the RUN, and then says nothing:
// the controller waits for its next message. SIGTERM makes the host write the
// ten messages, oldest first, and what it waits for.
TEST_F(HostSigtermTest, SigtermWritesTheLastMessagesAndWhatItWaitsFor) {
  StartHost();
  ASSERT_OK_AND_ASSIGN(guest_, ConnectUnix(time_travel_socket_));
  Send({.op = TimeTravelOp::kStart, .seq = 1, .time = 0});
  Bytes start_ack(kMessageBytes);
  ASSERT_OK_AND_ASSIGN(syscalls::ReceivedMessage ack,
                       syscalls::recvmsg(guest_, start_ack, kStartAckFds));
  ASSERT_EQ(ack.size, kMessageBytes);
  Send(
      {.op = TimeTravelOp::kRequest, .seq = kRequestSeq, .time = kRequestedNs});
  Receive();
  Send({.op = TimeTravelOp::kWait, .seq = kWaitSeq, .time = 0});
  Receive();
  TimeTravelMessage run = Receive();
  ASSERT_EQ(run.op, TimeTravelOp::kRun);
  Send({.op = TimeTravelOp::kAck, .seq = run.seq, .time = 0});
  // A round trip after the ACK: the host has read both before it can be told
  // to stop, so the report does not depend on which the host sees first.
  Send({.op = TimeTravelOp::kGet, .seq = kGetSeq, .time = 0});
  EXPECT_EQ(Receive(), (TimeTravelMessage{.op = TimeTravelOp::kAck,
                                          .seq = kGetSeq,
                                          .time = kRequestedNs}));

  int status = TerminateHost();
  EXPECT_TRUE(WIFEXITED(status)) << status;
  EXPECT_EQ(WEXITSTATUS(status), kStoppedExitStatus);
  ASSERT_OK_AND_ASSIGN(std::string report, ReadFileToString(ErrorPath()));
  EXPECT_THAT(
      absl::StrSplit(report, '\n', absl::SkipEmpty()),
      ElementsAre(
          absl::StrCat(kPrefix, "guest->host START time=0 seq=1 now=0"),
          absl::StrCat(kPrefix, "host->guest ACK time=0 seq=1 now=0"),
          absl::StrCat(kPrefix, "guest->host REQUEST time=100 seq=2 now=0"),
          absl::StrCat(kPrefix, "host->guest ACK time=0 seq=2 now=0"),
          absl::StrCat(kPrefix, "guest->host WAIT time=0 seq=3 now=0"),
          absl::StrCat(kPrefix, "host->guest ACK time=0 seq=3 now=0"),
          absl::StrCat(kPrefix, "host->guest RUN time=100 seq=1 now=100"),
          absl::StrCat(kPrefix, "guest->host ACK time=0 seq=1 now=100"),
          absl::StrCat(kPrefix, "guest->host GET time=0 seq=4 now=100"),
          absl::StrCat(kPrefix, "host->guest ACK time=100 seq=4 now=100"),
          absl::StrCat(kPrefix,
                       "terminated: waiting for a guest message; "
                       "disk 0: 0 requests in flight")));
}

// A host that no guest has reached has no messages: it says so.
TEST_F(HostSigtermTest, SigtermBeforeTheGuestConnectsSaysThereIsNoGuest) {
  StartHost();
  int status = TerminateHost();
  EXPECT_TRUE(WIFEXITED(status)) << status;
  EXPECT_EQ(WEXITSTATUS(status), kStoppedExitStatus);
  ASSERT_OK_AND_ASSIGN(std::string report, ReadFileToString(ErrorPath()));
  EXPECT_THAT(absl::StrSplit(report, '\n', absl::SkipEmpty()),
              ElementsAre(absl::StrCat(
                  kPrefix, "terminated: waiting for the guest to connect")));
}

}  // namespace
}  // namespace dcfs
