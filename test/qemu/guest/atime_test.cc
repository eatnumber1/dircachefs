// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Access times are the backing filesystem's own. Reads go through passthrough,
// so dcfs never sees them; after any kind of read a stat through dcfs gives
// exactly what the backing filesystem has, and an open that reads nothing
// changes nothing. Directories and symlinks are read from the cache: dcfs
// stamps their access time in its database by the relatime rule, never on the
// backing filesystem. (After a power cut: guest/fault_power_test.cc.)
// The comments name the checks of the shell script this replaced.
#include <fcntl.h>
#include <linux/fs.h>  // FS_NOATIME_FL
#include <sys/mman.h>
#include <sys/stat.h>  // IWYU pragma: keep (struct stat)

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep (FS_IOC_SETFLAGS)
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/coarse_clock.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/reclaim.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AllOf;
using ::testing::Ge;
using ::testing::Gt;
using ::testing::Le;
using ::testing::Ne;

constexpr size_t kPage = 4096;

// The access time of `path` (a symlink's own), to the nanosecond.
absl::StatusOr<absl::Time> Atime(std::string_view path) {
  ASSIGN_OR_RETURN(struct stat st,
                   BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW));
  return absl::TimeFromTimespec(st.st_atim);
}

// Sets the access time of `path` (a symlink's own) two days back and its
// modification time three, so that the relatime rule stamps any read.
absl::Status Age(std::string_view path) {
  constexpr absl::Duration kDay = absl::Hours(24);
  ASSIGN_OR_RETURN(absl::Time now, CoarseNow());
  absl::Time accessed = now - (2 * kDay);
  struct timespec times[2] = {absl::ToTimespec(accessed),
                              absl::ToTimespec(accessed - kDay)};
  return BackingUtimensat(DirFd::kCwd, path, times, AT_SYMLINK_NOFOLLOW);
}

absl::Status ReadOneByte(const FileDescriptor &file) {
  char byte = 0;
  return BackingRead(file, &byte, 1).status();
}

absl::Status OpenAndReadNothing(const std::string &path) {
  return BackingOpenat(DirFd::kCwd, path, O_RDONLY).status();
}

absl::Status ReadIt(const std::string &path) {
  return ReadFileToString(path).status();
}

absl::Status ReadWithoutAtime(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor file,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY | O_NOATIME));
  return ReadOneByte(file);
}

// Through a mapping, with the file closed before the read.
absl::Status ReadMapped(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor file,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY));
  ASSIGN_OR_RETURN(void *mapped, syscalls::mmap(nullptr, kPage, PROT_READ,
                                                MAP_PRIVATE, file, 0));
  RETURN_IF_ERROR(file.Close());
  [[maybe_unused]] char byte = *static_cast<volatile char *>(mapped);
  return syscalls::munmap(mapped, kPage);
}

// lsattr(1)'s ioctl, for which the kernel makes a private open of its own
// (FUSE's fileattr_get).
absl::Status ReadFlags(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor file,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY));
  int flags = 0;
  return BackingIoctl<FS_IOC_GETFLAGS>(file, &flags).status();
}

// A way to use a file, and whether it moves its access time.
struct Use {
  std::string_view name;
  absl::FunctionRef<absl::Status(const std::string &)> use;
  bool moves;
};
// The files, each named after its use; "flag" has chattr +A.
std::vector<Use> Uses() {
  return {{.name = "nothing", .use = OpenAndReadNothing, .moves = false},
          {.name = "read", .use = ReadIt, .moves = true},
          {.name = "flag", .use = ReadIt, .moves = false},
          {.name = "onoatime", .use = ReadWithoutAtime, .moves = false},
          {.name = "mmap", .use = ReadMapped, .moves = true},
          {.name = "lsattr", .use = ReadFlags, .moves = false}};
}

class AtimeTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_THAT(Mkdir(source_), IsOk());
    ASSERT_THAT(CountInto(daemon_.counters), IsOk());
  }

  void TearDown() override {
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
    // no-reclaim: a FORGET makes dcfs read the attributes again.
    EXPECT_THAT(NothingReclaimed(), IsOk());
  }

  // mount, restart-mount.
  absl::Status Start() {
    ASSIGN_OR_RETURN(
        mount_, StartDcfsMount({.source = source_,
                                .mountpoint = "/mnt",
                                .cache_db = absl::StrCat("/cache/", name_)}));
    ASSIGN_OR_RETURN(daemon_.pid, mount_->Running());
    return ListTree("/mnt").status();
  }

  std::string Src(std::string_view name) const {
    return absl::StrCat(source_, "/", name);
  }
  static std::string Mnt(std::string_view name) {
    return absl::StrCat("/mnt/", name);
  }

  absl::Status MakeAged(std::string_view name) const {
    RETURN_IF_ERROR(WriteFile(Src(name), name));
    return Age(Src(name));
  }

  // What dcfs serves for `name` is the backing file's access time exactly.
  // (dcfs's is read first; a stat changes nothing.)
  void ExpectServedIsBacking(std::string_view name) const {
    ASSERT_OK_AND_ASSIGN(absl::Time served, Atime(Mnt(name)));
    EXPECT_THAT(Atime(Src(name)), IsOkAndHolds(served)) << name;
  }

  std::string name_ =
      ::testing::UnitTest::GetInstance()->current_test_info()->name();
  std::string source_ = absl::StrCat(TestTmp(), "/", name_);
  DaemonCounters daemon_ = {.counters = absl::StrCat("/tmp/", name_),
                            .mount = "/mnt"};
  std::unique_ptr<DaemonMount> absl_nullable mount_;
};

// open-no-read-*, read-*, noatime-flag-*, o-noatime-*, mmap-*, lsattr-*, and
// after-restart-* of each.
TEST_F(AtimeTest, AFilesIsTheBackingFilesAfterEachUse) {
  for (const Use &use : Uses()) ASSERT_THAT(MakeAged(use.name), IsOk());
  {
    // The file's other flags stay. Without the extents flag ext4 moves the file
    // to block maps, and refuses to (EOPNOTSUPP) while its write is under way,
    // when the extent is still an unwritten one (fs/ext4/migrate.c:
    // ext4_ind_migrate, Linux v7.3).
    int flags = 0;
    ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                         BackingOpenat(DirFd::kCwd, Src("flag"), O_RDONLY));
    ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(file, &flags), IsOk());
    flags |= FS_NOATIME_FL;
    ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(file, &flags), IsOk());
  }
  ASSERT_THAT(Start(), IsOk());
  for (const Use &use : Uses()) {
    SCOPED_TRACE(use.name);
    ASSERT_OK_AND_ASSIGN(absl::Time before, Atime(Src(use.name)));
    ASSERT_THAT(use.use(Mnt(use.name)), IsOk());
    ExpectServedIsBacking(use.name);
    ASSERT_OK_AND_ASSIGN(absl::Time after, Atime(Src(use.name)));
    EXPECT_EQ(after != before, use.moves) << before << " then " << after;
  }
  ASSERT_THAT(mount_->Unmount(), IsOk());
  ASSERT_THAT(Start(), IsOk());
  for (const Use &use : Uses()) ExpectServedIsBacking(use.name);
}

// held-*, after-restart-held: a reader that keeps the file open, and a stat
// meanwhile.
TEST_F(AtimeTest, AnOpenFilesIsTheBackingFiles) {
  ASSERT_THAT(MakeAged("held"), IsOk());
  ASSERT_THAT(Start(), IsOk());
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                         BackingOpenat(DirFd::kCwd, Mnt("held"), O_RDONLY));
    ASSERT_OK_AND_ASSIGN(absl::Time before, Atime(Src("held")));
    ExpectServedIsBacking("held");
    ASSERT_THAT(ReadOneByte(file), IsOk());
    ExpectServedIsBacking("held");
    EXPECT_THAT(Atime(Src("held")), IsOkAndHolds(Ne(before)));
  }
  ExpectServedIsBacking("held");
  ASSERT_THAT(mount_->Unmount(), IsOk());
  ASSERT_THAT(Start(), IsOk());
  ExpectServedIsBacking("held");
}

// stat-from-cache, cached-is-backing.
TEST_F(AtimeTest, AClosedFilesComesFromTheCache) {
  // A page, which no filesystem keeps in the inode.
  ASSERT_THAT(WriteFile(Src("cached"), std::string(kPage, 'x')), IsOk());
  ASSERT_THAT(Age(Src("cached")), IsOk());
  ASSERT_THAT(Start(), IsOk());
  ASSERT_THAT(ReadIt(Mnt("cached")), IsOk());
  ASSERT_THAT(DropCachesQuiesced(source_), IsOk());
  ASSERT_THAT(WaitForForgets(daemon_), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t before, CostCgroupReadRequests("vdb"));
  ASSERT_OK_AND_ASSIGN(absl::Time served, Atime(Mnt("cached")));
  EXPECT_THAT(CostCgroupReadRequests("vdb"), IsOkAndHolds(before));
  EXPECT_THAT(Atime(Src("cached")), IsOkAndHolds(served));
  // The counter sees a read.
  ASSERT_THAT(ReadIt(Src("cached")), IsOk());
  EXPECT_THAT(CostCgroupReadRequests("vdb"), IsOkAndHolds(Gt(before)));
}

// A directory's listing and a symlink's reading: *-stamps, *-backing-untouched,
// *-second-*, *-stamp-survives-restart.
TEST_F(AtimeTest, DirectoriesAndSymlinksAreStampedInTheCacheAlone) {
  ASSERT_THAT(Mkdir(Src("d")), IsOk());
  ASSERT_THAT(WriteFile(Src("d/x")), IsOk());
  ASSERT_THAT(BackingSymlinkat("target", DirFd::kCwd, Src("l")), IsOk());
  // The first listing of d is dcfs's own, on the backing filesystem.
  ASSERT_THAT(Start(), IsOk());
  auto use = [](std::string_view name) {
    return name == "d" ? ListDirectory(Mnt("d")).status()
                       : syscalls::readlink(Mnt("l")).status();
  };
  std::vector<absl::Time> stamps;
  for (std::string_view name : {"d", "l"}) {
    SCOPED_TRACE(name);
    ASSERT_THAT(Age(Mnt(name)), IsOk());
    // The change time that this gave is before the read's stamp, or the rule
    // would stamp the second read too.
    ASSERT_THAT(WaitOutEveryStamp(), IsOk());
    ASSERT_OK_AND_ASSIGN(absl::Time backing, Atime(Src(name)));
    ASSERT_OK_AND_ASSIGN(absl::Time earliest, CoarseNow());
    ASSERT_THAT(use(name), IsOk());
    ASSERT_OK_AND_ASSIGN(absl::Time stamp, Atime(Mnt(name)));
    // Whichever clock dcfs reads, it is not past the next tick.
    ASSERT_OK_AND_ASSIGN(absl::Time latest, NextTick());
    EXPECT_THAT(stamp, AllOf(Ge(earliest), Le(latest)));
    EXPECT_THAT(Atime(Src(name)), IsOkAndHolds(backing));
    // Within the day, after the change time: nothing.
    ASSERT_THAT(WaitOutEveryStamp(), IsOk());
    ASSERT_THAT(use(name), IsOk());
    EXPECT_THAT(Atime(Mnt(name)), IsOkAndHolds(stamp));
    stamps.push_back(stamp);
  }
  ASSERT_THAT(mount_->Unmount(), IsOk());
  ASSERT_THAT(Start(), IsOk());
  EXPECT_THAT(Atime(Mnt("d")), IsOkAndHolds(stamps.front()));
  EXPECT_THAT(Atime(Mnt("l")), IsOkAndHolds(stamps.back()));
}

}  // namespace
}  // namespace dcfs
