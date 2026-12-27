// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/disk_counters.h"

#include <sys/sysmacros.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

constexpr std::string_view kUuid = "0123abcd-0000-4000-8000-000000000001";

// The device numbers of the disks.
constexpr int kSdMajor = 8;
constexpr int kDmMajor = 253;
// The reads of two disks, and of the devices on them, which do not count.
constexpr uint64_t kSdaReads = 10;
constexpr uint64_t kSdbReads = 20;
constexpr uint64_t kOtherReads = 5;
// Of a btrfs, whose major is 0.
constexpr int kAnonymousMinor = 40;

void MakeDirectories(const std::string &path) {
  for (size_t end = path.find('/', 1);; end = path.find('/', end + 1)) {
    absl::Status made = MakeDirectory(path.substr(0, end));
    if (StatusToErrno(made) != EEXIST) CHECK_OK(made);
    if (end == std::string::npos) return;
  }
}

void Link(const std::string &target, const std::string &path) {
  CHECK_OK(BackingSymlinkat(target, DirFd::kCwd, path));
}

TEST(ParseDiskStatTest, AddsWhatTheDiskCompleted) {
  // Reads, writes, discards, flushes; none in flight, then two.
  constexpr uint64_t kCompleted = 5 + 7 + 11 + 13;
  EXPECT_THAT(
      ParseDiskStat("  5 1 80 9  7 2 90 8  0 30 40  11 0 6 5  13 4\n"),
      IsOkAndHolds(DiskIos{.completed = kCompleted, .in_flight = false}));
  EXPECT_THAT(
      ParseDiskStat("5 1 80 9 7 2 90 8 2 30 40 11 0 6 5 13 4\n"),
      IsOkAndHolds(DiskIos{.completed = kCompleted, .in_flight = true}));
}

TEST(ParseDiskStatTest, RefusesAnotherText) {
  for (std::string_view text :
       {"", "5 1 80 9 7 2 90 8 0 30 40", "a disk", "5 1 80 9 7 2 90 8 x 30"}) {
    EXPECT_THAT(ParseDiskStat(text),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << text;
  }
}

TEST(DiskIosTest, OtherCountsAreNotEqual) {
  EXPECT_NE(DiskIos{.completed = 1}, DiskIos{.completed = 2});
}

// A sysfs of files and symlinks, laid out as the kernel's.
class DiskCountersTest : public testing::Test {
 protected:
  DiskCountersTest()
      : sysfs_(absl::StrCat(
            testing::TempDir(), "/sysfs-",
            testing::UnitTest::GetInstance()->current_test_info()->name())) {
    MakeDirectories(Path("dev/block"));
  }

  std::string Path(std::string_view name) const {
    return absl::StrCat(sysfs_, "/", name);
  }

  // The device `number` at devices/`name`, with `reads` completed.
  void Device(std::string_view name, std::string_view number, uint64_t reads) {
    std::string directory = Path(absl::StrCat("devices/", name));
    MakeDirectories(directory);
    CHECK_OK(WriteStringToFile(absl::StrCat(directory, "/dev"),
                               absl::StrCat(number, "\n")));
    SetReads(name, reads);
    Link(directory, Path(absl::StrCat("dev/block/", number)));
  }
  void SetReads(std::string_view name, uint64_t reads) {
    CHECK_OK(WriteStringToFile(Path(absl::StrCat("devices/", name, "/stat")),
                               absl::StrCat(reads,
                                            " 0 0 0 0 0 0 0 0 0 0 0 0 0 0 "
                                            "0 0\n")));
  }
  void Partition(std::string_view name, std::string_view number,
                 uint64_t reads) {
    Device(name, number, reads);
    CHECK_OK(WriteStringToFile(
        Path(absl::StrCat("devices/", name, "/partition")), "1\n"));
  }
  // `name` is made of `below`.
  void MadeOf(std::string_view name, std::string_view below) {
    std::string slaves = Path(absl::StrCat("devices/", name, "/slaves"));
    MakeDirectories(slaves);
    Link(Path(absl::StrCat("devices/", below)),
         absl::StrCat(slaves, "/", below.substr(below.rfind('/') + 1)));
  }

  std::string sysfs_;
};

TEST_F(DiskCountersTest, AWholeDiskIsItsOwn) {
  Device("sda", "8:0", kSdaReads);
  MakeDirectories(Path("devices/sda/slaves"));
  ASSERT_OK_AND_ASSIGN(DiskCounters counters,
                       DiskCounters::Of(makedev(kSdMajor, 0), kUuid, sysfs_));
  EXPECT_EQ(counters.disks(), 1);
  EXPECT_THAT(counters.Read(), IsOkAndHolds(DiskIos{.completed = kSdaReads}));
  SetReads("sda", kSdbReads);
  EXPECT_THAT(counters.Read(), IsOkAndHolds(DiskIos{.completed = kSdbReads}));
}

// Another partition of the disk wakes it as well.
TEST_F(DiskCountersTest, APartitionIsItsWholeDisk) {
  Device("sda", "8:0", kSdaReads);
  Partition("sda/sda1", "8:1", kOtherReads);
  ASSERT_OK_AND_ASSIGN(DiskCounters counters,
                       DiskCounters::Of(makedev(kSdMajor, 1), kUuid, sysfs_));
  EXPECT_THAT(counters.Read(), IsOkAndHolds(DiskIos{.completed = kSdaReads}));
}

// LUKS on a RAID of two partitions, one disk of which is in it twice.
TEST_F(DiskCountersTest, ADeviceMadeOfOthersIsTheDisksBelow) {
  Device("sda", "8:0", kSdaReads);
  Partition("sda/sda1", "8:1", kOtherReads);
  Partition("sda/sda2", "8:2", kOtherReads);
  Device("sdb", "8:16", kSdbReads);
  Device("md0", "9:0", kOtherReads);
  MadeOf("md0", "sda/sda1");
  MadeOf("md0", "sda/sda2");
  MadeOf("md0", "sdb");
  Device("dm-0", "253:0", kOtherReads);
  MadeOf("dm-0", "md0");
  ASSERT_OK_AND_ASSIGN(DiskCounters counters,
                       DiskCounters::Of(makedev(kDmMajor, 0), kUuid, sysfs_));
  EXPECT_EQ(counters.disks(), 2);
  EXPECT_THAT(counters.Read(),
              IsOkAndHolds(DiskIos{.completed = kSdaReads + kSdbReads}));
}

TEST_F(DiskCountersTest, ABtrfsIsAllItsDisks) {
  Device("sda", "8:0", kSdaReads);
  Device("sdb", "8:16", kSdbReads);
  std::string members = Path(absl::StrCat("fs/btrfs/", kUuid, "/devices"));
  MakeDirectories(members);
  for (std::string_view name : {"sda", "sdb"}) {
    Link(Path(absl::StrCat("devices/", name)),
         absl::StrCat(members, "/", name));
  }
  ASSERT_OK_AND_ASSIGN(
      DiskCounters counters,
      DiskCounters::Of(makedev(0, kAnonymousMinor), kUuid, sysfs_));
  EXPECT_EQ(counters.disks(), 2);
  EXPECT_THAT(counters.Read(),
              IsOkAndHolds(DiskIos{.completed = kSdaReads + kSdbReads}));
}

// A sysfs that is not as the kernel's is an error, and not a disk that sleeps.
TEST_F(DiskCountersTest, AFileThatCannotBeReadIsAnError) {
  std::string disk = Path("devices/sda");
  auto of = [this] {
    return DiskCounters::Of(makedev(kSdMajor, 0), kUuid, sysfs_).status();
  };
  EXPECT_EQ(StatusToErrno(of()), ENOENT) << "no device of the number";
  Device("sda", "8:0", kSdaReads);
  ASSERT_THAT(of(), IsOk());
  // In the order in which they are read, the last first.
  RemoveAll(disk + "/stat");
  EXPECT_EQ(StatusToErrno(of()), ENOENT) << "no stat";
  RemoveAll(disk + "/dev");
  EXPECT_EQ(StatusToErrno(of()), ENOENT) << "no dev";
  MakeDirectories(disk + "/dev");
  EXPECT_EQ(StatusToErrno(of()), EISDIR) << "a dev that cannot be read";
  MakeDirectories(disk + "/slaves");
  Link("nothing", disk + "/slaves/sdb");
  EXPECT_EQ(StatusToErrno(of()), ENOENT) << "a disk below that is not there";
  RemoveAll(disk + "/slaves");
  ASSERT_THAT(WriteStringToFile(disk + "/slaves", ""), IsOk());
  EXPECT_EQ(StatusToErrno(of()), ENOTDIR) << "slaves is a file";
  Link("partition", disk + "/partition");
  EXPECT_EQ(StatusToErrno(of()), ELOOP) << "a partition that leads nowhere";
}

TEST_F(DiskCountersTest, ABtrfsWhoseDisksCannotBeListedIsAnError) {
  std::string filesystem = Path(absl::StrCat("fs/btrfs/", kUuid));
  MakeDirectories(filesystem);
  ASSERT_THAT(WriteStringToFile(filesystem + "/devices", ""), IsOk());
  EXPECT_EQ(
      StatusToErrno(DiskCounters::Of(makedev(0, kAnonymousMinor), kUuid, sysfs_)
                        .status()),
      ENOTDIR);
}

TEST_F(DiskCountersTest, CountersThatCannotBeReadAreAnError) {
  Device("sda", "8:0", kSdaReads);
  ASSERT_THAT(WriteStringToFile(Path("devices/sda/stat"), "a disk\n"), IsOk());
  ASSERT_OK_AND_ASSIGN(DiskCounters text,
                       DiskCounters::Of(makedev(kSdMajor, 0), kUuid, sysfs_));
  EXPECT_THAT(text.Read(), StatusIs(absl::StatusCode::kInvalidArgument));
  RemoveAll(Path("devices/sda/stat"));
  MakeDirectories(Path("devices/sda/stat"));
  ASSERT_OK_AND_ASSIGN(DiskCounters directory,
                       DiskCounters::Of(makedev(kSdMajor, 0), kUuid, sysfs_));
  EXPECT_EQ(StatusToErrno(directory.Read().status()), EISDIR);
}

TEST_F(DiskCountersTest, AFilesystemWithNoDiskHasNone) {
  EXPECT_THAT(DiskCounters::Of(makedev(0, kAnonymousMinor), kUuid, sysfs_),
              StatusIs(absl::StatusCode::kNotFound));
}

}  // namespace
}  // namespace dcfs
