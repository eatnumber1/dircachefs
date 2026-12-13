// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The QEMU command line scripts/run-qemu.sh gives a guest's disks. Every
// virtio-blk disk (a test's own, the fillers between them, a root file
// system's) runs with event_idx off: with it on a disk of an emulated guest
// sometimes stopped completing I/O, which hung about 7% of the runs of two
// tests (row F1499).
// The cure is one word of one line; this is what fails when it goes.
#include <cstdlib>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/run_qemu_fake.h"

namespace dcfs::testonly {
namespace {

using RunQemuDisksTest = RunQemuFake;

TEST_F(RunQemuDisksTest, EveryVirtioBlkDiskRunsWithEventIdxOff) {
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
  std::ifstream in(args);
  for (std::string arg; std::getline(in, arg);) {
    if (absl::StartsWith(arg, "virtio-blk")) disks.push_back(arg);
  }
  ASSERT_EQ(disks.size(), 5u) << out;
  for (const std::string &disk : disks) {
    const std::vector<std::string_view> properties = absl::StrSplit(disk, ',');
    EXPECT_THAT(properties, testing::Contains("event_idx=off")) << disk;
  }
}

}  // namespace
}  // namespace dcfs::testonly
