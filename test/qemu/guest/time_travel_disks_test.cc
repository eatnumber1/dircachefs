// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Several disks under `time-travel=ext` (row F1540): a guest with vda, vdb
// and vdc, each its own vhost-user device on the one controller. The disks
// are told apart by size (16, 8 and 4 MiB), so that the order the kernel
// probes them in is checked, not assumed. vda is the test's directory, which
// guest/init mounts, so the requests here go to vdb and vdc. A write to vdb
// and a read of vdc are in flight together: each completes at its own
// latency of guest time, the read (the shorter) first, and the two overlap,
// as they would on two real disks. The target passes `--time-travel`.
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <thread>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/time_travel_disk.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

constexpr std::uint64_t kMiB = std::uint64_t{1} << 20;
constexpr std::uint64_t kFirstDiskBytes = 16 * kMiB;
constexpr std::uint64_t kSecondDiskBytes = 8 * kMiB;
constexpr std::uint64_t kThirdDiskBytes = 4 * kMiB;
// The guest time the code around a request costs (as in
// time_travel_disk_clock_test): a request takes its latency plus less.
constexpr std::int64_t kMaxFixedCostNs = 10'000;
// The cost of starting the two threads, in guest time.
constexpr std::int64_t kMaxStartCostNs = 1'000'000;

// Whether the target was built for time travel (qemu_cc_test's time_travel
// passes `--time-travel`): then a guest without the disks is a failure.
bool built_for_time_travel = false;

// One request on its own thread: when it was done, on the guest's clock.
struct Completion {
  absl::Status status;
  std::int64_t done_ns = 0;
};

class TimeTravelDisksTest : public ::testing::Test {
 protected:
  void SetUp() override {
    if (!built_for_time_travel) GTEST_SKIP() << "not a time-travel target";
    ASSERT_OK_AND_ASSIGN(latencies_, ReadDiskLatencies());
    ASSERT_OK_AND_ASSIGN(second_, DirectDisk::Open("/dev/vdb"));
    ASSERT_OK_AND_ASSIGN(third_, DirectDisk::Open("/dev/vdc"));
  }

  DiskLatencies latencies_;
  std::unique_ptr<DirectDisk> second_;
  std::unique_ptr<DirectDisk> third_;
};

// The kernel registers the devices in the order of the command line's
// words, and virtio_blk names them in the order it probes them, so the first
// disk the host serves is vda.
TEST_F(TimeTravelDisksTest, TheDisksAreNamedInTheOrderOfTheCommandLine) {
  ASSERT_OK_AND_ASSIGN(std::uint64_t first, DiskBytes("vda"));
  ASSERT_OK_AND_ASSIGN(std::uint64_t second, DiskBytes("vdb"));
  ASSERT_OK_AND_ASSIGN(std::uint64_t third, DiskBytes("vdc"));
  EXPECT_EQ(first, kFirstDiskBytes);
  EXPECT_EQ(second, kSecondDiskBytes);
  EXPECT_EQ(third, kThirdDiskBytes);
}

TEST_F(TimeTravelDisksTest, EachDiskTakesItsRequestsLatency) {
  ASSERT_OK_AND_ASSIGN(std::int64_t wrote, second_->Write(0));
  ASSERT_OK_AND_ASSIGN(std::int64_t read, third_->Read(0));
  auto write_latency = static_cast<std::int64_t>(latencies_.write_ns);
  auto read_latency = static_cast<std::int64_t>(latencies_.read_ns);
  EXPECT_GE(wrote, write_latency);
  EXPECT_LT(wrote, write_latency + kMaxFixedCostNs);
  EXPECT_GE(read, read_latency);
  EXPECT_LT(read, read_latency + kMaxFixedCostNs);
}

// Both requests start together. Time is the shared calendar's: the read's
// completion is the earlier, and the write's does not wait for it, so the
// whole takes the longer latency and not the sum of the two.
TEST_F(TimeTravelDisksTest, RequestsOnTwoDisksCompleteAtTheirOwnTimes) {
  ASSERT_OK_AND_ASSIGN(std::int64_t start, GuestNanoseconds());
  Completion write;
  Completion read;
  std::thread writer([&] {
    write.status = second_->Write(0).status();
    absl::StatusOr<std::int64_t> now = GuestNanoseconds();
    write.done_ns = now.ok() ? *now : 0;
  });
  std::thread reader([&] {
    read.status = third_->Read(0).status();
    absl::StatusOr<std::int64_t> now = GuestNanoseconds();
    read.done_ns = now.ok() ? *now : 0;
  });
  writer.join();
  reader.join();
  ASSERT_THAT(write.status, IsOk());
  ASSERT_THAT(read.status, IsOk());

  auto write_latency = static_cast<std::int64_t>(latencies_.write_ns);
  auto read_latency = static_cast<std::int64_t>(latencies_.read_ns);
  ASSERT_LT(read_latency, write_latency);
  EXPECT_GE(write.done_ns - start, write_latency);
  EXPECT_LT(write.done_ns - start, write_latency + kMaxStartCostNs);
  EXPECT_GE(read.done_ns - start, read_latency);
  EXPECT_LT(read.done_ns - start, read_latency + kMaxStartCostNs);
  EXPECT_LT(read.done_ns, write.done_ns);
}

}  // namespace
}  // namespace dcfs

int main(int argc, char **argv) {
  ::testing::InitGoogleTest(&argc, argv);
  for (std::string_view argument :
       dcfs::SpanOf(argv, static_cast<size_t>(argc)).subspan(1)) {
    if (argument == "--time-travel") {
      dcfs::built_for_time_travel = true;
    }
  }
  return RUN_ALL_TESTS();
}
