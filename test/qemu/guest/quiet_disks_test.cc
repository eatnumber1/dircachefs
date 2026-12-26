// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The disks of a quiet guest hold the share of the writeback threshold that
// guest/init's quiet_kernel gives them where the kernel needs it: on Linux
// 6.12, a disk that has not written back lately has a share of 0, and the
// first dirty page of it wakes a flusher; from 6.18 the kernel floors the
// share, and every disk keeps 0 (docs/design.md, "Whose cgroup a write is
// charged to"). The choice by kernel is tried on canned trees, as
// dirty_pin_test does, and the real guest is read back.
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;

// A sysfs and a /proc of `release` with the disks disk0 (254:0) and disk1
// (254:16), and a loop device with no size, each bdi's min_ratio_fine 0.
std::string Tree(std::string_view name, std::string_view release) {
  std::string root = absl::StrCat(TestTmp(), "/", name);
  for (std::string_view dir :
       {"", "/proc", "/proc/sys", "/proc/sys/kernel", "/sys", "/sys/block",
        "/sys/block/disk0", "/sys/block/disk1", "/sys/block/loop0",
        "/sys/class", "/sys/class/bdi", "/sys/class/bdi/254:0",
        "/sys/class/bdi/254:16", "/sys/class/bdi/7:0"}) {
    EXPECT_THAT(Mkdir(absl::StrCat(root, dir)), IsOk());
  }
  EXPECT_THAT(WriteFile(absl::StrCat(root, "/proc/sys/kernel/osrelease"),
                        absl::StrCat(release, "\n")),
              IsOk());
  for (const auto &[disk, dev, size] :
       {std::tuple<std::string_view, std::string_view, std::string_view>{
            "disk0", "254:0", "2048"},
        {"disk1", "254:16", "65536"},
        {"loop0", "7:0", "0"}}) {
    EXPECT_THAT(
        WriteFile(absl::StrCat(root, "/sys/block/", disk, "/size"), size),
        IsOk());
    EXPECT_THAT(WriteFile(absl::StrCat(root, "/sys/block/", disk, "/dev"),
                          absl::StrCat(dev, "\n")),
                IsOk());
    EXPECT_THAT(
        WriteFile(absl::StrCat(root, "/sys/class/bdi/", dev, "/min_ratio_fine"),
                  "0\n"),
        IsOk());
  }
  return root;
}

std::string Share(const std::string &root, std::string_view dev) {
  absl::StatusOr<std::string> value = ReadFileToString(
      absl::StrCat(root, "/sys/class/bdi/", dev, "/min_ratio_fine"));
  return value.ok() ? std::string(absl::StripAsciiWhitespace(*value)) : "?";
}

TEST(QuietDisksTest, AKernelWithoutTheFloorGivesEachDiskItsShare) {
  for (std::string_view release : {"6.12.122", "6.17.1-0-virt", "5.15.0"}) {
    std::string root = Tree(absl::StrCat("old-", release), release);
    EXPECT_THAT(DiskWritebackProblems(root), SizeIs(2)) << release;
    ASSERT_THAT(ReserveDiskWriteback(root), IsOk());
    // 40 percent of 100 * BDI_RATIO_SCALE (10000) over the two disks with a
    // size, none for the loop device that has none.
    EXPECT_EQ(Share(root, "254:0"), "200000") << release;
    EXPECT_EQ(Share(root, "254:16"), "200000") << release;
    EXPECT_EQ(Share(root, "7:0"), "0") << release;
    EXPECT_THAT(DiskWritebackProblems(root), IsEmpty()) << release;
  }
}

TEST(QuietDisksTest, AKernelWithTheFloorTouchesNoBdi) {
  for (std::string_view release : {"6.18.68", "7.3.9", "6.19.0", "10.1"}) {
    std::string root = Tree(absl::StrCat("new-", release), release);
    EXPECT_THAT(DiskWritebackProblems(root), IsEmpty()) << release;
    ASSERT_THAT(ReserveDiskWriteback(root), IsOk());
    EXPECT_EQ(Share(root, "254:0"), "0") << release;
    EXPECT_EQ(Share(root, "254:16"), "0") << release;
    EXPECT_THAT(DiskWritebackProblems(root), IsEmpty()) << release;
  }
}

TEST(QuietDisksTest, AShareWhereNoneBelongsIsRefused) {
  std::string root = Tree("share-on-new", "6.18.68");
  ASSERT_THAT(
      WriteFile(absl::StrCat(root, "/sys/class/bdi/254:0/min_ratio_fine"),
                "200000\n"),
      IsOk());
  std::vector<std::string> problems = DiskWritebackProblems(root);
  ASSERT_THAT(problems, SizeIs(1));
  EXPECT_THAT(problems[0], HasSubstr("254:0/min_ratio_fine reads '200000'"));
}

TEST(QuietDisksTest, AReleaseThatIsNoVersionIsRefused) {
  std::string root = Tree("odd", "weird");
  EXPECT_THAT(DiskWritebackProblems(root),
              ::testing::ElementsAre(HasSubstr("osrelease")));
}

TEST(QuietDisksTest, EveryDiskOfTheRunningGuestHoldsWhatItShould) {
  EXPECT_THAT(DiskWritebackProblems(), IsEmpty());
}

}  // namespace
}  // namespace dcfs
