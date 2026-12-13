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
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "gtest/gtest.h"
#include "test/qemu/run_qemu_fake.h"

namespace dcfs::testonly {
namespace {

using RunQemuDisksTest = RunQemuFake;

TEST_F(RunQemuDisksTest, EventIdxIsOffForEveryVirtioDevice) {
  const std::string args = (work_ / "args").string();
  env_ = absl::StrCat("FAKE_QEMU_ARGS=", args, " ");
  std::ofstream(work_ / "rootfs") << "";
  flags_ = absl::StrCat("--rootfs ", (work_ / "rootfs").string(), " ");
  int status = -1;
  // vdb and vdd: the harness fills vda and vdc, and the root file system
  // is a fifth disk.
  const std::string out =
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

}  // namespace
}  // namespace dcfs::testonly
