// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The QEMU command line scripts/run-qemu.sh gives a guest: event_idx is off
// for every virtio device, by one -global, and the disks (a test's own, the
// fillers between them, a root file system's) are all there. With it on, a
// queue of a one-CPU emulated guest sometimes stopped being served (row
// F1499); guest/virtio_event_idx_test.cc reads what a guest negotiated, and
// this is what fails, without a guest, when the word goes.
#include <cstdlib>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/run_qemu_fake.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
constexpr char kPassedLog[] =
    "MEM total=201326592 min_avail=150000000 peak_used=40000000 "
    "peak_shmem=1000000\nDCFS-TEST-EXIT=0\n";
class RunQemuDisksTest : public RunQemuFake {
 protected:
  // The value of -smp on the QEMU line of a --unit run with the environment
  // `env`, the fake's arguments one to a line.
  std::string SmpValue(std::string_view env) {
    std::string args = (work_ / "args").string();
    env_ = absl::StrCat(env, " FAKE_QEMU_ARGS=", args, " ");
    int status = -1;
    std::string out = Run("--unit", kPassedLog, &status);
    EXPECT_EQ(status, 0) << out;
    absl::StatusOr<std::string> recorded = ReadFileToString(args);
    if (!recorded.ok()) {
      ADD_FAILURE() << recorded.status() << "\n" << out;
      return "";
    }
    bool next = false;
    for (std::string_view arg : absl::StrSplit(*recorded, '\n')) {
      if (next) return std::string(arg);
      next = arg == "-smp";
    }
    ADD_FAILURE() << "no -smp on the QEMU line\n" << out;
    return "";
  }
};

TEST_F(RunQemuDisksTest, EventIdxIsOffForEveryVirtioDevice) {
  std::string args = (work_ / "args").string();
  env_ = absl::StrCat("FAKE_QEMU_ARGS=", args, " ");
  std::ofstream(work_ / "rootfs") << "";
  flags_ = absl::StrCat("--rootfs ", (work_ / "rootfs").string(), " ");
  int status = -1;
  // vdb and vdd: the harness fills vda and vdc, and the root file system
  // is a fifth disk.
  std::string out =
      Run("boot.sh vdb:ext4:8M vdd:xfs:8M",
          "MEM total=268435456 min_avail=200000000 peak_used=50000000 "
          "peak_shmem=1000000\nALL-TESTS-PASSED\n",
          &status);
  ASSERT_EQ(status, 0) << out;
  std::vector<std::string> disks;
  int globals = 0;
  std::ifstream in(args);
  for (std::string arg; std::getline(in, arg);) {
    if (absl::StartsWith(arg, "virtio-blk")) disks.push_back(arg);
    if (arg == "virtio-device.event_idx=off") ++globals;
  }
  // One -global for every virtio device, the SCSI controller's and the
  // serial port's too, not a word on each disk.
  EXPECT_EQ(globals, 1) << out;
  ASSERT_EQ(disks.size(), 5u) << out;
}

// Under TCG a guest has one possible CPU more than it runs, so that QEMU's
// atomics are real (row F1578). KVM is as asked.
TEST_F(RunQemuDisksTest, AOneCpuTcgGuestHasTwoPossibleCpus) {
  EXPECT_EQ(SmpValue("DCFS_FORCE_TCG=1"), "1,maxcpus=2");
}

TEST_F(RunQemuDisksTest, ATwoCpuTcgGuestHasThreePossibleCpus) {
  EXPECT_EQ(SmpValue("DCFS_FORCE_TCG=1 DCFS_FORCE_CPUS=2"), "2,maxcpus=3");
}

TEST_F(RunQemuDisksTest, AThreeCpuTcgGuestHasFourPossibleCpus) {
  EXPECT_EQ(SmpValue("DCFS_FORCE_TCG=1 DCFS_FORCE_CPUS=3"), "3,maxcpus=4");
}

TEST_F(RunQemuDisksTest, AKvmGuestHasOnlyItsCpus) {
  ASSERT_THAT(WriteStringToFile((work_ / "kvm").string(), ""), IsOk());
  EXPECT_EQ(
      SmpValue(absl::StrCat("DCFS_KVM_DEVICE=", (work_ / "kvm").string())),
      "1");
}

// An xfs disk made without the dcfs_xfs_mkfs= word would be a plain xfs, which
// lacks the features dcfs's tests need and fails nothing: the runner refuses.
TEST_F(RunQemuDisksTest, AnXfsDiskWithoutTheMkfsWordIsRefused) {
  xfs_word_ = false;
  int status = 0;
  std::string out = Run("boot.sh vdb:xfs:8M", "ALL-TESTS-PASSED\n", &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_THAT(out, testing::HasSubstr("dcfs_xfs_mkfs"));
}

// $DCFS_BLOCK_SIZE (the native btrfs xfstests guests ask for 4096): the disks
// of the specs get that logical and physical block size, so a guest's
// min_dio_alignment is that; the fillers between them and the root file system
// keep QEMU's default.
TEST_F(RunQemuDisksTest, BlockSizeIsOnTheSpecDisksOnly) {
  std::string args = (work_ / "args").string();
  env_ = absl::StrCat("DCFS_BLOCK_SIZE=4096 FAKE_QEMU_ARGS=", args, " ");
  ASSERT_THAT(WriteStringToFile((work_ / "rootfs").string(), ""), IsOk());
  flags_ = absl::StrCat("--rootfs ", (work_ / "rootfs").string(), " ");
  int status = -1;
  std::string out =
      Run("boot.sh vdb:ext4:8M vdd:xfs:8M",
          "MEM total=268435456 min_avail=200000000 peak_used=50000000 "
          "peak_shmem=1000000\nALL-TESTS-PASSED\n",
          &status);
  ASSERT_EQ(status, 0) << out;
  std::vector<std::string> disks;
  ASSERT_OK_AND_ASSIGN(std::string recorded, ReadFileToString(args));
  for (std::string_view arg : absl::StrSplit(recorded, '\n')) {
    if (absl::StartsWith(arg, "virtio-blk")) disks.emplace_back(arg);
  }
  ASSERT_EQ(disks.size(), 5u) << out;
  constexpr char kSized[] = "logical_block_size=4096,physical_block_size=4096";
  // vda is a filler, vdb a spec, vdc a filler, vdd a spec, vde the root.
  constexpr size_t kFirstSpec = 1;
  constexpr size_t kSecondSpec = 3;
  for (size_t i = 0; i < disks.size(); ++i) {
    bool sized = i == kFirstSpec || i == kSecondSpec;
    EXPECT_EQ(absl::StrContains(disks[i], kSized), sized) << disks[i] << "\n"
                                                          << out;
  }
}

}  // namespace
}  // namespace dcfs
