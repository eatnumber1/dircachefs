// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// scripts/run-qemu.sh --ram-disks: the disk-specs name disks in the guest's
// RAM, so the host makes no image, runs no mkfs and attaches no drive, the
// specs go to the guest on the kernel command line, and the archive of the
// mkfs tools is appended to the initramfs. What needs the disks to outlive the
// guest is refused.
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "test/qemu/run_qemu_calls.h"

namespace dcfs {
namespace {

using ::testing::AnyOf;
using ::testing::Contains;
using ::testing::Each;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;

class RunQemuRamDisksTest : public RunQemuCalls {
 protected:
  void SetUp() override {
    RunQemuCalls::SetUp();
    Write("fstools.cpio.gz", "FSTOOLS");
    Write("modules.cpio.gz", "MODULES");
  }

  std::vector<std::string> RamDisks(std::vector<std::string> more = {}) const {
    more.insert(more.begin(), {"--ram-disks", Path("fstools.cpio.gz")});
    return more;
  }
};

TEST_F(RunQemuRamDisksTest, WithoutItTheDisksAreDrivesMadeOnTheHost) {
  Outcome outcome = Run({.disks = {"vdb:ext4:8M", "vdc:xfs:8M"}});
  ASSERT_TRUE(outcome.passed) << outcome.output;
  EXPECT_THAT(GuestArguments(), Contains("-drive"));
  EXPECT_THAT(GuestArguments(), Each(Not(HasSubstr("dcfs_ramdisks"))));
  EXPECT_THAT(CallsOf("mkfs-xfs"), SizeIs(1));
}

// The pair a test's latency noise shows in: the guest's wall time, and the CPU
// the host spent while QEMU ran. The mkfs is before QEMU, so not in it.
TEST_F(RunQemuRamDisksTest, TheTimeLineLeavesOutTheMkfs) {
  constexpr double kMkfsSeconds = 1.5;
  Write("mkfs-cpu-ms", "1500");
  Outcome outcome = Run({.disks = {"vdc:xfs:8M"}});
  ASSERT_TRUE(outcome.passed) << outcome.output;
  ASSERT_EQ(Contents("mkfs-cpu-used"), "1500");
  std::string cpu;
  ASSERT_TRUE(RE2::PartialMatch(
      outcome.output,
      R"((?m)^run-qemu\.sh: time: guest wall [0-9.]+ s, host CPU ([0-9.]+) s )"
      R"(\(user [0-9.]+, system [0-9.]+\), host CPU pressure)",
      &cpu))
      << outcome.output;
  double seconds = 0;
  ASSERT_TRUE(absl::SimpleAtod(cpu, &seconds)) << cpu;
  EXPECT_LT(seconds, kMkfsSeconds) << outcome.output;
}

TEST_F(RunQemuRamDisksTest, NothingIsMadeOnTheHost) {
  Outcome outcome =
      Run({.options = RamDisks(), .disks = {"vdb:ext4:64M", "vdc:xfs:320M"}});
  ASSERT_TRUE(outcome.passed) << outcome.output;
  EXPECT_THAT(CallsOf("mke2fs"), IsEmpty());
  EXPECT_THAT(CallsOf("mkfs-xfs"), IsEmpty());
  std::vector<std::string> arguments = GuestArguments();
  EXPECT_THAT(arguments,
              Each(Not(AnyOf(HasSubstr("-drive"), HasSubstr("virtio-blk"),
                             HasSubstr(".img")))));
  EXPECT_THAT(FilesOf("tmp"), Each(Not(HasSubstr(".img"))));
  // In bytes: the guest parses no size.
  constexpr std::string_view kSpecs = "vdb:ext4:67108864,vdc:xfs:335544320";
  EXPECT_THAT(arguments,
              Contains(HasSubstr(absl::StrCat("dcfs_ramdisks=", kSpecs))));
  EXPECT_THAT(SerialLog(),
              HasSubstr(absl::StrCat("run-qemu.sh: RAM disks: ", kSpecs)));
  EXPECT_EQ(Initramfs(), "BASEFSTOOLS");
}

TEST_F(RunQemuRamDisksTest, TheToolsFollowTheModules) {
  Outcome outcome =
      Run({.options = RamDisks({"--modules", Path("modules.cpio.gz")}),
           .disks = {"vdb:ext4:8M"}});
  ASSERT_TRUE(outcome.passed) << outcome.output;
  EXPECT_EQ(Initramfs(), "BASEMODULESFSTOOLS");
}

// bazel test --test_env=DCFS_RAM_DISKS=0 puts a test back on host disks, to
// see whether a RAM disk hides something.
TEST_F(RunQemuRamDisksTest, TheKnobPutsTheDisksBackOnTheHost) {
  environment_ = environment_.With("DCFS_RAM_DISKS", "0");
  Outcome outcome =
      Run({.options = RamDisks(), .disks = {"vdb:ext4:8M", "vdc:xfs:8M"}});
  ASSERT_TRUE(outcome.passed) << outcome.output;
  EXPECT_THAT(GuestArguments(), Contains("-drive"));
  EXPECT_THAT(GuestArguments(), Each(Not(HasSubstr("dcfs_ramdisks"))));
  EXPECT_THAT(CallsOf("mkfs-xfs"), SizeIs(1));
  EXPECT_EQ(Initramfs(), "BASE");
}

TEST_F(RunQemuRamDisksTest, TheKnobIsZeroOrOne) {
  environment_ = environment_.With("DCFS_RAM_DISKS", "off");
  ExpectRefused({.options = RamDisks(), .disks = {"vdb:ext4:8M"}},
                "DCFS_RAM_DISKS='off' is not 0 or 1");
}

TEST_F(RunQemuRamDisksTest, DisksThatMustOutliveTheGuestAreRefused) {
  constexpr std::string_view kBoots = "excludes --boots and --power-cut";
  ExpectRefused({.options = RamDisks({"--power-cut", "before"}),
                 .disks = {"vdb:ext4:8M"}},
                kBoots);
  ExpectRefused(
      {.options = RamDisks({"--boots", "2"}), .disks = {"vdb:ext4:8M"}},
      kBoots);
}

TEST_F(RunQemuRamDisksTest, AGuestThatDoesNotRunAScriptIsRefused) {
  constexpr std::string_view kImages = "neither --rootfs nor --systemd-image";
  ExpectRefused({.options = RamDisks({"--rootfs", Path("kernel")}),
                 .disks = {"vdb:ext4:8M"}},
                kImages);
  ExpectRefused({.options = RamDisks({"--systemd-image", Path("kernel"),
                                      "--qemu-img", Path("bin/qemu-img")}),
                 .disks = {"vdb:ext4:8M"}},
                kImages);
  ExpectRefused({.options = RamDisks(), .disks = {"vdb:ext4:8M"}, .unit = true},
                kImages);
}

TEST_F(RunQemuRamDisksTest, ASpecTheGuestCannotMakeIsRefused) {
  ExpectRefused({.options = RamDisks(), .disks = {"vdb:ext4:8M:-O casefold"}},
                "mkfs options are not supported");
  ExpectRefused({.options = RamDisks(), .disks = {"vdb:ext4:8T"}},
                "is not a size");
  ExpectRefused({.options = RamDisks(), .disks = {"vdb:ext4:0"}},
                "is not a size");
  ExpectRefused({.options = RamDisks(), .disks = {"sda:ext4:8M"}},
                "SCSI disks cannot be RAM disks");
}

}  // namespace
}  // namespace dcfs
