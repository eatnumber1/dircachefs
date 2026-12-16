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
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/run_qemu_fake.h"

namespace dcfs::testonly {
namespace {

using ::absl_testing::IsOk;
using RunQemuDisksTest = RunQemuFake;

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
}  // namespace dcfs::testonly
