// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Tests of the host's questions to QEMU's monitor (qemu_monitor.h): what is
// made of the replies QEMU 10.0.13 gave in a probe (microvm, one virtio-blk
// disk, paused), and the dialogue with a fake monitor on a socket.
#include "test/qemu/qemu_monitor.h"

#include <sys/socket.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

constexpr std::string_view kDevice = "/machine/peripheral-anon/device[0]";

// The monitor echoes a command as its readline takes it, a character at a
// time with cursor keys, and ends the echo with CR LF.
std::string Echo(std::string_view command) {
  std::string echo;
  for (size_t length = 1; length <= command.size(); ++length) {
    absl::StrAppend(&echo, command.substr(0, length), "\x1b[K");
    for (size_t back = 0; back < length; ++back) {
      absl::StrAppend(&echo, "\x1b[D");
    }
  }
  return absl::StrCat(echo, "\r\n");
}

constexpr std::string_view kQueueStatus =
    "/machine/peripheral-anon/device[0]:\r\n"
    "  device_name:          virtio-blk\r\n"
    "  queue_index:          0\r\n"
    "  inuse:                1\r\n"
    "  used_idx:             65535\r\n"
    "  signalled_used:       65535\r\n"
    "  signalled_used_valid: true\r\n"
    "  last_avail_idx:       2\r\n"
    "  shadow_avail_idx:     2\r\n"
    "  VRing:\r\n"
    "    num:          1024\r\n";

TEST(QemuMonitorTest, TheEchoAndThePromptAreNotTheOutput) {
  EXPECT_EQ(HmpOutput(absl::StrCat(Echo("info block"), "d0 (#block190)\r\n",
                                   "    Cache mode: writeback\r\n(qemu) ")),
            "d0 (#block190)\n    Cache mode: writeback\n");
  EXPECT_EQ(HmpOutput(absl::StrCat(Echo("info virtio"), "(qemu) ")), "");
}

TEST(QemuMonitorTest, TheDevicesAreThePathsAndNamesOfInfoVirtio) {
  std::vector<VirtioDevice> devices = ParseVirtioDevices(
      "/machine/peripheral-anon/device[0] [virtio-blk]\n"
      "/machine/peripheral-anon/device[1] [virtio-serial]\n"
      "No other lines\n");
  ASSERT_EQ(devices.size(), 2);
  EXPECT_EQ(devices[0].path, kDevice);
  EXPECT_EQ(devices[0].name, "virtio-blk");
  EXPECT_EQ(devices[1].name, "virtio-serial");
  EXPECT_THAT(ParseVirtioDevices("No VirtIO devices\n"), testing::IsEmpty());
}

TEST(QemuMonitorTest, TheQueueLineHasTheIndexesAndWhatQemuHoldsUncompleted) {
  // used_idx wrapped: 2 taken, 65535 completed, so 3 are not completed.
  EXPECT_EQ(FormatQueueStatus(
                kDevice, 0,
                HmpOutput(absl::StrCat(Echo("x"), kQueueStatus, "(qemu) "))),
            "QEMU-STATE queue /machine/peripheral-anon/device[0] 0: "
            "last_avail_idx=2 used_idx=65535 shadow_avail_idx=2 "
            "signalled_used=65535 inuse=1 taken_not_completed=3\n");
}

TEST(QemuMonitorTest, AnErrorOfTheMonitorIsTheQueueLine) {
  EXPECT_EQ(
      FormatQueueStatus(kDevice, 3, "Error: Invalid virtqueue number 3\n"),
      "QEMU-STATE queue /machine/peripheral-anon/device[0] 3: "
      "Error: Invalid virtqueue number 3\n");
}

TEST(QemuMonitorTest, PrefixLinesMarksEachLineAndSkipsBlankOnes) {
  EXPECT_EQ(PrefixLines("info block", "a\n\n  b\n"),
            "QEMU-STATE info block: a\nQEMU-STATE info block:   b\n");
}

// A monitor on a socket: the banner, and for each command the echo, the
// canned reply for it and the prompt. `commands` collects what it was sent.
// At the command `close_at` it ends mid-reply.
constexpr size_t kNeverCloses = static_cast<size_t>(-1);

class FakeMonitor {
 public:
  FakeMonitor(FileDescriptor end,
              std::vector<std::pair<std::string, std::string>> replies,
              size_t close_at)
      : end_(std::move(end)),
        replies_(std::move(replies)),
        close_at_(close_at),
        thread_([this] { Serve(); }) {}
  FakeMonitor(const FakeMonitor &) = delete;
  FakeMonitor &operator=(const FakeMonitor &) = delete;
  FakeMonitor(FakeMonitor &&) = delete;
  FakeMonitor &operator=(FakeMonitor &&) = delete;
  ~FakeMonitor() { thread_.join(); }
  const std::vector<std::string> &commands() const { return commands_; }

 private:
  void Send(std::string_view text) {
    ASSERT_THAT(syscalls::send(end_, text.data(), text.size(), MSG_NOSIGNAL),
                absl_testing::IsOk());
  }

  void Serve() {
    Send("QEMU 10.0.13 monitor - type 'help' for more information\r\n(qemu) ");
    std::string line;
    for (const auto &[command, reply] : replies_) {
      while (!absl::StrContains(line, '\n')) {
        absl::StatusOr<std::string> got = ReadAvailable(end_);
        if (!got.ok() || got->empty()) return;
        line.append(*got);
      }
      commands_.push_back(line.substr(0, line.size() - 1));
      line.clear();
      if (commands_.size() - 1 == close_at_) {
        // Dies mid-reply: the echo and half the reply, and no prompt.
        Send(absl::StrCat(Echo(commands_.back()),
                          reply.substr(0, reply.size() / 2)));
        end_ = FileDescriptor();
        return;
      }
      Send(absl::StrCat(Echo(commands_.back()), reply, "(qemu) "));
    }
  }

  FileDescriptor end_;
  std::vector<std::pair<std::string, std::string>> replies_;
  size_t close_at_;
  std::vector<std::string> commands_;
  std::thread thread_;
};

std::vector<std::pair<std::string, std::string>> OneDiskReplies() {
  return {
      {"info virtio",
       "/machine/peripheral-anon/device[0] [virtio-blk]\r\n"
       "/machine/peripheral-anon/device[1] [virtio-serial]\r\n"},
      {"info virtio-queue-status /machine/peripheral-anon/device[0] 0",
       std::string(kQueueStatus)},
      {"info virtio-queue-element /machine/peripheral-anon/device[0] 0",
       "Error: Region caches not initialized\r\n"},
      {"info block", "d0 (#block190): disk.img (raw)\r\n"},
      {"info blockstats", "d0: rd_operations=0 wr_operations=7\r\n"},
  };
}

TEST(QemuMonitorTest, EachBlockDeviceIsAskedItsQueueAndTheBlockLayerIsAsked) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  FakeMonitor fake(std::move(pair.second), OneDiskReplies(), kNeverCloses);
  std::string state;
  ASSERT_THAT(QueryQemuState(pair.first, state), absl_testing::IsOk());
  EXPECT_EQ(
      state,
      "QEMU-STATE monitor: QEMU 10.0.13 monitor - type 'help' for more "
      "information\n"
      "QEMU-STATE device /machine/peripheral-anon/device[0] [virtio-blk]\n"
      "QEMU-STATE queue /machine/peripheral-anon/device[0] 0: "
      "last_avail_idx=2 used_idx=65535 shadow_avail_idx=2 "
      "signalled_used=65535 inuse=1 taken_not_completed=3\n"
      "QEMU-STATE element /machine/peripheral-anon/device[0] 0: "
      "Error: Region caches not initialized\n"
      "QEMU-STATE info block: d0 (#block190): disk.img (raw)\n"
      "QEMU-STATE info blockstats: d0: rd_operations=0 wr_operations=7\n");
  EXPECT_THAT(
      fake.commands(),
      testing::ElementsAre(
          "info virtio",
          "info virtio-queue-status /machine/peripheral-anon/device[0] 0",
          "info virtio-queue-element /machine/peripheral-anon/device[0] 0",
          "info block", "info blockstats"));
}

TEST(QemuMonitorTest, WithoutABlockDeviceOnlyTheBlockLayerIsAsked) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  FakeMonitor fake(std::move(pair.second),
                   {{"info virtio", "No VirtIO devices\r\n"},
                    {"info block", ""},
                    {"info blockstats", ""}},
                   kNeverCloses);
  std::string state;
  ASSERT_THAT(QueryQemuState(pair.first, state), absl_testing::IsOk());
  EXPECT_THAT(state, testing::HasSubstr("QEMU-STATE no virtio-blk device\n"));
  EXPECT_THAT(state, testing::Not(testing::HasSubstr("queue")));
}

// QEMU ending is the monitor's end (its death shows as end-of-file at once):
// no error, and what was gathered before it is still there.
TEST(QemuMonitorTest, AMonitorThatClosesMidReplyKeepsWhatWasGathered) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  FakeMonitor fake(std::move(pair.second), OneDiskReplies(), 1);
  std::string state;
  EXPECT_THAT(QueryQemuState(pair.first, state), absl_testing::IsOk());
  EXPECT_EQ(
      state,
      "QEMU-STATE monitor: QEMU 10.0.13 monitor - type 'help' for more "
      "information\n"
      "QEMU-STATE device /machine/peripheral-anon/device[0] [virtio-blk]\n"
      "QEMU-STATE monitor closed: QEMU ended\n");
}

// QEMU ends after its banner: the first command is sent to a peer that is
// gone, which is EPIPE, as a send does after the end of a unix socket's peer.
// (No thread: the banner is in the socket and the peer closed before the
// question, so the send always fails.)
TEST(QemuMonitorTest, ASendToAMonitorThatIsGoneIsQemusEnd) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  std::string_view banner =
      "QEMU 10.0.13 monitor - type 'help' for more information\r\n(qemu) ";
  ASSERT_THAT(
      syscalls::send(pair.second, banner.data(), banner.size(), MSG_NOSIGNAL),
      absl_testing::IsOk());
  pair.second = FileDescriptor();
  std::string state;
  EXPECT_THAT(QueryQemuState(pair.first, state), absl_testing::IsOk());
  EXPECT_EQ(state,
            "QEMU-STATE monitor: QEMU 10.0.13 monitor - type 'help' for more "
            "information\n"
            "QEMU-STATE monitor closed: QEMU ended\n");
}

TEST(QemuMonitorTest, AMonitorThatNeverSaysAnythingEndsWithQemu) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  pair.second = FileDescriptor();
  std::string state;
  EXPECT_THAT(QueryQemuState(pair.first, state), absl_testing::IsOk());
  EXPECT_EQ(state, "QEMU-STATE monitor closed: QEMU ended\n");
}

}  // namespace
}  // namespace dcfs
