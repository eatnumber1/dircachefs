// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How scripts/run-qemu.sh lays out and formats the disks: with the Bazel-built
// mkfs tools it is given and logs, never a host's; and which device each disk
// is. That it takes no command from PATH is run_qemu_limit_test's.
#include <sys/types.h>

#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/run_qemu_calls.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Contains;
using ::testing::ContainsRegex;
using ::testing::Each;
using ::testing::ElementsAre;
using ::testing::EndsWith;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::StartsWith;

constexpr off_t kMebibyte = off_t{1} << 20;
// SHA-256 of the words the files of the test hold (sha256sum).
constexpr std::string_view kKernelDigest =
    "a204d4ad1de3e9b07751899e5cf4d4a3017328c41372c70fdcc8db9587bb38fb";
constexpr std::string_view kBaseDigest =
    "cbf36a964ba8c0894fcc9ec491b4d1dd94d221a7dc88308e9c6b892445a8574b";
constexpr std::string_view kModulesDigest =
    "50964deae0f4d193bd7a256d4aaa5e7e0311b87b2654d9ec47b87e5e69e7383d";
constexpr std::string_view kBaseModulesDigest =
    "14b55fb6426b116ef52e51a0b00d907d8b40f8de2ad454688acd7abf92b6a034";
constexpr std::string_view kController = "virtio-scsi-device,id=scsi0";

// The argument that attaches the SCSI disk `name` as LUN `lun`.
std::string ScsiDisk(std::string_view name, int lun) {
  return absl::StrCat("scsi-hd,drive=", name,
                      ",bus=scsi0.0,scsi-id=0,lun=", lun);
}

class RunQemuMkfsTest : public RunQemuCalls {
 protected:
  // The disks of one of each file system, for a unit test's guest.
  static Invocation OneOfEach(std::string_view ext4 = "vdb:ext4:8M") {
    return {.disks = {std::string(ext4), "vdc:xfs:8M", "vdd:btrfs:8M"},
            .unit = true};
  }
  static auto CountOf(const std::vector<std::string> &arguments,
                      std::string_view word) {
    return absl::c_count_if(arguments, [&](std::string_view argument) {
      return absl::StrContains(argument, word);
    });
  }
};

TEST_F(RunQemuMkfsTest, TheGivenToolsMakeTheDisksAndAreLogged) {
  for (std::string_view name : {"mkfs.ext4", "mkfs.xfs", "mkfs.btrfs"}) {
    ASSERT_THAT(syscalls::symlink("qemu-img", Path(absl::StrCat("bin/", name))),
                IsOk());
  }
  environment_ = environment_.With("PATH", Path("bin"));
  Outcome outcome = Run(OneOfEach());
  ASSERT_TRUE(outcome.passed) << outcome.output;
  EXPECT_THAT(
      CallsOf("mke2fs"),
      ElementsAre(AllOf(
          StartsWith(absl::StrCat("MKE2FS_CONFIG=", Path("mke2fs.conf"), " ")),
          HasSubstr(" -t ext4 "), EndsWith(Path("tmp/vdb.img")))));
  EXPECT_THAT(CallsOf("mkfs-xfs"), ElementsAre(EndsWith(Path("tmp/vdc.img"))));
  EXPECT_THAT(CallsOf("mkfs-btrfs"),
              ElementsAre(EndsWith(Path("tmp/vdd.img"))));
  for (std::string_view name : {"mkfs.ext4", "mkfs.xfs", "mkfs.btrfs"}) {
    EXPECT_THAT(CallsOf(name), IsEmpty()) << "a " << name << " of the host ran";
  }
  std::string log = SerialLog();
  for (std::string_view tool :
       {"mke2fs: bin/mke2fs", "mke2fs.conf: mke2fs.conf",
        "mkfs.xfs: bin/mkfs-xfs", "mkfs.btrfs: bin/mkfs-btrfs"}) {
    EXPECT_THAT(
        log, HasSubstr(absl::StrCat(
                 "run-qemu.sh: ",
                 absl::StrReplaceAll(tool, {{": ", ": " + Path("")}}), "\n")));
  }
}

// An encoding must be given at mkfs time: the kernel cannot load one when the
// feature is switched on under a mounted file system.
TEST_F(RunQemuMkfsTest, AnExt4SpecCarriesMke2fsOptions) {
  Outcome outcome = Run(OneOfEach("vdb:ext4:8M:-O casefold -E encoding=utf8"));
  ASSERT_TRUE(outcome.passed) << outcome.output;
  EXPECT_THAT(CallsOf("mke2fs"),
              ElementsAre(ContainsRegex(
                  " -U .* -O casefold -E hash_seed=.*,encoding=utf8 ")));
}

TEST_F(RunQemuMkfsTest, OptionsForAnotherFileSystemAreRefused) {
  ExpectRefused(OneOfEach("vdb:xfs:8M:-O casefold"), "only supported for ext4");
}

TEST_F(RunQemuMkfsTest, AHostsToolIsRefused) {
  tools_[1] = "/usr/sbin/mke2fs";
  ExpectRefused(OneOfEach(), "looks like a host path");
}

TEST_F(RunQemuMkfsTest, TheToolsAreRequired) {
  tools_.clear();
  ExpectRefused(OneOfEach(), "are required");
}

// Two runs are told apart by the digests of what the guest booted.
TEST_F(RunQemuMkfsTest, TheLogHasTheDigestOfWhatTheGuestBoots) {
  Write("kernel", "KERNEL");
  Write("modules.cpio.gz", "MODULES");
  Invocation invocation = OneOfEach();
  invocation.options = {"--modules", Path("modules.cpio.gz")};
  Outcome outcome = Run(invocation);
  ASSERT_TRUE(outcome.passed) << outcome.output;
  EXPECT_EQ(Initramfs(), "BASEMODULES");
  std::string log = SerialLog();
  EXPECT_THAT(log, HasSubstr(absl::StrCat("run-qemu.sh: sha256 kernel ",
                                          kKernelDigest, " ")));
  EXPECT_THAT(log, HasSubstr(absl::StrCat("run-qemu.sh: sha256 initramfs-base ",
                                          kBaseDigest, " ")));
  EXPECT_THAT(log, HasSubstr(absl::StrCat("run-qemu.sh: sha256 modules ",
                                          kModulesDigest, " ")));
  EXPECT_THAT(log, HasSubstr(absl::StrCat("run-qemu.sh: sha256 initramfs ",
                                          kBaseModulesDigest, " ")));
}

TEST_F(RunQemuMkfsTest, AFileThatCannotBeReadHasNoDigest) {
  kernel_ = "/";
  Outcome outcome = Run(OneOfEach());
  EXPECT_THAT(SerialLog(),
              HasSubstr("run-qemu.sh: sha256 kernel unavailable "));
  EXPECT_EQ(Initramfs(), "BASE");
}

// A LUN each behind one controller: the microvm's fifth virtio-mmio device
// would share the clock's interrupt.
TEST_F(RunQemuMkfsTest, ScsiDisksShareOneController) {
  constexpr int kSmall = 8;
  constexpr int kMiddle = 16;
  constexpr int kLarge = 32;
  Outcome outcome =
      Run({.disks = {"sda:ext4:8M", "sdb:xfs:16M", "sdc:btrfs:32M"}});
  ASSERT_TRUE(outcome.passed) << outcome.output;
  std::vector<std::string> arguments = GuestArguments();
  EXPECT_THAT(arguments, Contains(kController).Times(1));
  EXPECT_THAT(arguments, Contains(ScsiDisk("sda", 0)).Times(1));
  EXPECT_THAT(arguments, Contains(ScsiDisk("sdb", 1)).Times(1));
  EXPECT_THAT(arguments, Contains(ScsiDisk("sdc", 2)).Times(1));
  EXPECT_THAT(arguments, Each(Not(HasSubstr("virtio-blk-device"))));
  EXPECT_THAT(FileSize(Path("tmp/sda.img")), IsOkAndHolds(kSmall * kMebibyte));
  EXPECT_THAT(FileSize(Path("tmp/sdb.img")), IsOkAndHolds(kMiddle * kMebibyte));
  EXPECT_THAT(FileSize(Path("tmp/sdc.img")), IsOkAndHolds(kLarge * kMebibyte));
  EXPECT_THAT(CallsOf("mke2fs"), ElementsAre(EndsWith(Path("tmp/sda.img"))));
  EXPECT_THAT(CallsOf("mkfs-xfs"), ElementsAre(EndsWith(Path("tmp/sdb.img"))));
  EXPECT_THAT(CallsOf("mkfs-btrfs"),
              ElementsAre(EndsWith(Path("tmp/sdc.img"))));
}

// The guest finds a disk by its LUN, so a gap in the letters is a gap in them.
TEST_F(RunQemuMkfsTest, AScsiDisksLunIsItsLetter) {
  constexpr int kLunOfD = 3;
  Outcome outcome = Run({.disks = {"sdb:ext4:8M", "sdd:ext4:8M"}});
  ASSERT_TRUE(outcome.passed) << outcome.output;
  EXPECT_THAT(GuestArguments(), Contains(ScsiDisk("sdb", 1)).Times(1));
  EXPECT_THAT(GuestArguments(), Contains(ScsiDisk("sdd", kLunOfD)).Times(1));
}

TEST_F(RunQemuMkfsTest, KeptImagesAreUsedAsTheyAre) {
  Invocation invocation = {.options = {"--keep-disks", Path("keep")},
                           .disks = {"sda:ext4:8M", "sdb:xfs:16M"}};
  ASSERT_TRUE(Run(invocation).passed);
  Write("keep/sdb.img", "FIRSTBOOT");
  Outcome outcome = Run(invocation);
  ASSERT_TRUE(outcome.passed) << outcome.output;
  EXPECT_THAT(CallsOf("mke2fs"), IsEmpty());
  EXPECT_THAT(CallsOf("mkfs-xfs"), IsEmpty());
  EXPECT_THAT(outcome.output,
              HasSubstr(absl::StrCat("run-qemu.sh: keeping ",
                                     Path("keep/sdb.img"), "\n")));
  EXPECT_EQ(Contents("keep/sdb.img"), "FIRSTBOOT");
  EXPECT_THAT(GuestArguments(), Contains(ScsiDisk("sdb", 1)).Times(1));
}

// The disks run-qemu.sh adds are lettered after the virtio-blk specs alone.
TEST_F(RunQemuMkfsTest, AfterScsiDisksTheAddedDisksAreVdaAndVdb) {
  Write("image", "");
  ASSERT_THAT(MakeDirectory(Path("coverage")), IsOk());
  environment_ = environment_.With("COVERAGE_DIR", Path("coverage"));
  // The fake guest leaves no profile, so the run fails: not what is asked.
  Run({.options = {"--systemd-image", Path("image"), "--qemu-img",
                   Path("bin/qemu-img"), "--cov-script", "x",
                   "--cov-llvm-profdata", "x", "--cov-llvm-cov", "x",
                   "--cov-collect", "x", "--cov-object", "x"},
       .disks = {"sda:ext4:8M", "sdb:xfs:16M"}});
  std::vector<std::string> arguments = GuestArguments();
  EXPECT_THAT(arguments, Contains(HasSubstr("dcfs_systemd=/dev/vda1")));
  EXPECT_THAT(arguments, Contains(HasSubstr("dcfs_cov=/dev/vdb")));
  EXPECT_THAT(arguments, Contains(kController).Times(1));
}

TEST_F(RunQemuMkfsTest, ScsiAndVirtioDisksCanBeGivenTogether) {
  Outcome outcome = Run({.disks = {"vdb:ext4:8M", "sda:ext4:8M"}});
  ASSERT_TRUE(outcome.passed) << outcome.output;
  EXPECT_THAT(GuestArguments(), Contains(ScsiDisk("sda", 0)).Times(1));
  // vdb, and a filler for vda.
  EXPECT_EQ(CountOf(GuestArguments(), "virtio-blk-device"), 2);
}

TEST_F(RunQemuMkfsTest, WithoutAScsiDiskThereIsNoController) {
  Outcome outcome = Run({.disks = {"vdb:ext4:8M"}});
  ASSERT_TRUE(outcome.passed) << outcome.output;
  EXPECT_THAT(GuestArguments(), Each(Not(HasSubstr("scsi"))));
}

TEST_F(RunQemuMkfsTest, AnUnknownDiskNameIsRefused) {
  ExpectRefused({.disks = {"hda:ext4:8M"}}, "not a disk name");
}

}  // namespace
}  // namespace dcfs
