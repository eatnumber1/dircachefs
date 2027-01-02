// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Reading files while the disk of the cache is full (row F3122,
// formal/full_cache.tla). The source can open and read them, so dcfs does too,
// though it cannot record that they are open. The kernel reads an open file
// without asking dcfs and the source moves its access time, so what the cache
// says of that time is then wrong: a stat gives the source's, while the file is
// open, after it, and in the next run, however this one ended.

#include <fcntl.h>
#include <sys/stat.h>  // IWYU pragma: keep (struct stat)
#include <sys/wait.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <ctime>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

constexpr std::string_view kContents = "contents\n";
// Before the files' change times, so that relatime moves it at the first read.
constexpr time_t kOldAtime = 1000;

absl::StatusOr<absl::Time> AtimeOf(const std::string &path) {
  ASSIGN_OR_RETURN(struct stat st, BackingFstatat(DirFd::kCwd, path, 0));
  return absl::TimeFromTimespec(st.st_atim);
}

// A file system for the cache: a full one takes a removal in its own way.
struct CacheDisk {
  std::string_view fs;
  std::string_view device;
  std::string_view options;
  // What a start says while the disk is full.
  std::string_view refusal;
};

class FullCacheReadTest : public ::testing::TestWithParam<CacheDisk> {
 protected:
  static constexpr int kSpares = 40;

  void SetUp() override {
    for (const std::string &dir : {source_, mnt_, cache_}) {
      ASSERT_THAT(Mkdir(dir), IsOk());
    }
    const CacheDisk &disk = GetParam();
    ASSERT_THAT(BackingMount(std::string(disk.device).c_str(), cache_,
                             std::string(disk.fs).c_str(), 0,
                             std::string(disk.options).c_str()),
                IsOk());
    for (std::string_view name : {"/a", "/b"}) {
      std::string path = absl::StrCat(source_, name);
      ASSERT_THAT(WriteFile(path, kContents), IsOk());
      std::array<struct timespec, 2> times = {
          {{.tv_sec = kOldAtime, .tv_nsec = 0},
           {.tv_sec = 0, .tv_nsec = UTIME_OMIT}}};
      ASSERT_THAT(BackingUtimensat(DirFd::kCwd, path, times.data(), 0), IsOk());
    }
    ASSERT_NO_FATAL_FAILURE(Start());
    // dcfs has the attributes of both from here on.
    for (std::string_view name : {"/a", "/b"}) {
      ASSERT_THAT(AtimeOf(absl::StrCat(mnt_, name)),
                  IsOkAndHolds(absl::FromTimeT(kOldAtime)));
    }
  }

  void TearDown() override {
    // (ARunAfterAnUnmountHasTheAccessTime unmounts dcfs with the disk full.)
    EXPECT_THAT(OkIfErrno(BackingUnlinkat(DirFd::kCwd, filler_, 0), ENOENT),
                IsOk());
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
    mount_.reset();
    // The disks are the next test's too.
    for (std::string_view name :
         {"/db", "/db-wal", "/db-shm", "/db-recorded"}) {
      EXPECT_THAT(
          OkIfErrno(BackingUnlinkat(DirFd::kCwd, absl::StrCat(cache_, name), 0),
                    ENOENT),
          IsOk());
    }
    EXPECT_THAT(BackingUmount2(cache_, 0), IsOk());
    if (noatime_) EXPECT_THAT(BackingUmount2(source_, 0), IsOk());
    for (std::string_view name : {"/a", "/b"}) {
      EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, absl::StrCat(source_, name), 0),
                  IsOk());
    }
    for (const std::string &dir : {source_, mnt_, cache_}) {
      EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, dir, AT_REMOVEDIR), IsOk());
    }
  }

  void Start() {
    ASSERT_OK_AND_ASSIGN(
        mount_, StartDcfsMount({.source = source_,
                                .mountpoint = mnt_,
                                .cache_db = absl::StrCat(cache_, "/db")}));
  }

  // Every block of the cache's disk, the last ones in ever smaller parts.
  void FillCache() {
    constexpr size_t kChunk = size_t{1} << 20;
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor fill,
        BackingOpenat(DirFd::kCwd, filler_, O_WRONLY | O_CREAT | O_EXCL, 0600));
    off_t size = 0;
    for (off_t chunk{kChunk}; chunk > 0;) {
      if (BackingFallocate(fill, 0, size, chunk).ok()) {
        size += chunk;
      } else {
        chunk /= 2;
      }
    }
    // What fallocate leaves (xfs keeps some blocks from it).
    std::string rest(kChunk, 'f');
    while (!rest.empty()) {
      if (absl::StatusOr<size_t> wrote =
              BackingPwrite(fill, rest.data(), rest.size(), size);
          wrote.ok()) {
        size += static_cast<off_t>(*wrote);
      } else {
        rest.resize(rest.size() / 2);
      }
    }
    ASSERT_THAT(BackingFsync(fill), IsOk());
    ExpectCacheIsFull();
  }

  // The same, but for files that FreeSpare removes one by one. By then
  // everything that dcfs wrote is on the disk: what it writes next may need a
  // new block.
  void FillCacheButSpares() {
    // chosen: two blocks each, together more than a change needs.
    constexpr size_t kSpareBytes = 8192;
    for (int i = 0; i < kSpares; ++i) {
      ASSERT_THAT(WriteFile(Spare(i), std::string(kSpareBytes, 's')), IsOk());
    }
    ASSERT_NO_FATAL_FAILURE(FillCache());
  }

  void FreeSpare(int i) {
    ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, Spare(i), 0), IsOk());
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor dir,
        BackingOpenat(DirFd::kCwd, cache_, O_RDONLY | O_DIRECTORY));
    ASSERT_THAT(BackingSyncfs(dir), IsOk());
  }

  std::string Spare(int i) const { return absl::StrCat(cache_, "/spare", i); }

  // A change is refused: it has to be recorded before it is made.
  void ExpectCacheIsFull() {
    EXPECT_EQ(StatusToErrno(Mkdir(absl::StrCat(mnt_, "/new"))), ENOSPC);
  }

  void FreeCache() {
    ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, filler_, 0), IsOk());
    // Some give the blocks back only when the removal is on the disk.
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor dir,
        BackingOpenat(DirFd::kCwd, cache_, O_RDONLY | O_DIRECTORY));
    ASSERT_THAT(BackingSyncfs(dir), IsOk());
  }

  bool MarkIsThere() const {
    return BackingFstatat(DirFd::kCwd, absl::StrCat(cache_, "/db-recorded"), 0)
        .ok();
  }

  // The run goes on over a source with noatime.
  void RestartWithNoatime() {
    ASSERT_THAT(mount_->Unmount(), IsOk());
    ASSERT_THAT(
        BackingMount(source_.c_str(), source_, "none", MS_BIND, nullptr),
        IsOk());
    noatime_ = true;
    ASSERT_THAT(BackingMount("", source_, "", MS_REMOUNT | MS_BIND | MS_NOATIME,
                             nullptr),
                IsOk());
    ASSERT_NO_FATAL_FAILURE(Start());
    ASSERT_THAT(AtimeOf(absl::StrCat(mnt_, "/a")),
                IsOkAndHolds(absl::FromTimeT(kOldAtime)));
  }

  absl::StatusOr<FileDescriptor> OpenServed(std::string_view name) const {
    return BackingOpenat(DirFd::kCwd, absl::StrCat(mnt_, name), O_RDONLY);
  }

  static absl::StatusOr<std::string> Read(const FileDescriptor &fd) {
    // chosen: more than kContents.
    constexpr size_t kReadBytes = 64;
    std::array<char, kReadBytes> buf{};
    ASSIGN_OR_RETURN(size_t n, BackingPread(fd, buf.data(), buf.size(), 0));
    return std::string(buf.data(), n);
  }

  // dcfs gives `name` the access time that the source has, which a read moved.
  void ExpectMovedAtime(std::string_view name) const {
    ASSERT_OK_AND_ASSIGN(absl::Time native,
                         AtimeOf(absl::StrCat(source_, name)));
    EXPECT_GT(native, absl::FromTimeT(kOldAtime)) << name << " was not read";
    EXPECT_THAT(AtimeOf(absl::StrCat(mnt_, name)), IsOkAndHolds(native))
        << name;
  }

  // Opens, reads and closes `name`.
  void ReadServed(std::string_view name) const {
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd, OpenServed(name));
    EXPECT_THAT(Read(fd), IsOkAndHolds(std::string(kContents)));
  }

  std::string source_ = absl::StrCat(TestTmp(), "/src");
  std::string mnt_ = absl::StrCat(TestTmp(), "/mnt");
  std::string cache_ = absl::StrCat(TestTmp(), "/cache");
  std::string filler_ = absl::StrCat(cache_, "/filler");
  bool noatime_ = false;
  absl_nullable std::unique_ptr<DaemonMount> mount_;
};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(FullCacheReadTest, AFileIsOpenedAndReadAndItsAccessTimeIsTheSources) {
  ASSERT_NO_FATAL_FAILURE(FillCache());
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor first, OpenServed("/a"));
    EXPECT_THAT(Read(first), IsOkAndHolds(std::string(kContents)));
    ExpectMovedAtime("/a");
    // One that joins it.
    ASSERT_OK_AND_ASSIGN(FileDescriptor second, OpenServed("/a"));
    EXPECT_THAT(Read(second), IsOkAndHolds(std::string(kContents)));
    ExpectMovedAtime("/a");
  }
  ExpectMovedAtime("/a");
  ExpectCacheIsFull();
}

// A read there moves no access time, and so the next start need not know of it.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(FullCacheReadTest, WithNoatimeTheCacheStaysAsGoodAsItWas) {
  ASSERT_NO_FATAL_FAILURE(RestartWithNoatime());
  ASSERT_NO_FATAL_FAILURE(FillCache());
  ASSERT_NO_FATAL_FAILURE(ReadServed("/a"));
  EXPECT_TRUE(MarkIsThere());
  ASSERT_THAT(mount_->Crash(), IsOk());
  ASSERT_NO_FATAL_FAILURE(FreeCache());
  ASSERT_NO_FATAL_FAILURE(Start());
  EXPECT_THAT(AtimeOf(absl::StrCat(mnt_, "/a")),
              IsOkAndHolds(absl::FromTimeT(kOldAtime)));
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(FullCacheReadTest, ARunAfterACrashHasTheAccessTime) {
  ASSERT_NO_FATAL_FAILURE(FillCache());
  ASSERT_NO_FATAL_FAILURE(ReadServed("/a"));
  EXPECT_FALSE(MarkIsThere());
  ASSERT_THAT(mount_->Crash(), IsOk());
  ASSERT_NO_FATAL_FAILURE(FreeCache());
  ASSERT_NO_FATAL_FAILURE(Start());
  ExpectMovedAtime("/a");
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(FullCacheReadTest, ARunAfterAnUnmountHasTheAccessTime) {
  ASSERT_NO_FATAL_FAILURE(FillCache());
  ASSERT_NO_FATAL_FAILURE(ReadServed("/a"));
  ASSERT_THAT(mount_->Unmount(), IsOk());
  ASSERT_NO_FATAL_FAILURE(FreeCache());
  ASSERT_NO_FATAL_FAILURE(Start());
  ExpectMovedAtime("/a");
}

// With the disk full still, a start says so and mounts nothing.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(FullCacheReadTest, AStartSaysThatTheDiskIsFull) {
  ASSERT_NO_FATAL_FAILURE(FillCache());
  ASSERT_THAT(mount_->Unmount(), IsOk());
  mount_.reset();
  EXPECT_THAT(
      StartDcfsMount({.source = source_,
                      .mountpoint = mnt_,
                      .cache_db = absl::StrCat(cache_, "/db")})
          .status(),
      StatusIs(absl::StatusCode::kInternal, HasSubstr(GetParam().refusal)));
}

// fsck needs no space to look at a killed daemon's cache.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(FullCacheReadTest, FsckChecksACacheOnAFullDisk) {
  ASSERT_NO_FATAL_FAILURE(FillCache());
  ASSERT_THAT(mount_->Crash(), IsOk());
  mount_.reset();
  std::vector<std::string> argv = {"fsck.dcfs", "-y", "-o",
                                   absl::StrCat("cache_db=", cache_, "/db"),
                                   source_};
  ASSERT_OK_AND_ASSIGN(ProgramRun fsck,
                       RunProgram(kDcfsBinary, argv, Capture::kOutput));
  EXPECT_EQ(fsck.wait_status, W_EXITCODE(0, 0)) << fsck.output;
  ASSERT_NO_FATAL_FAILURE(FreeCache());
  ASSERT_NO_FATAL_FAILURE(Start());
}

// Nor to look at the cache that an unmount left, as at a boot.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(FullCacheReadTest, FsckChecksAStoppedCacheOnAFullDisk) {
  ASSERT_NO_FATAL_FAILURE(FillCache());
  ASSERT_THAT(mount_->Unmount(), IsOk());
  mount_.reset();
  std::vector<std::string> argv = {"fsck.dcfs", "-n", "-o",
                                   absl::StrCat("cache_db=", cache_, "/db"),
                                   source_};
  ASSERT_OK_AND_ASSIGN(ProgramRun fsck,
                       RunProgram(kDcfsBinary, argv, Capture::kOutput));
  EXPECT_EQ(fsck.wait_status, W_EXITCODE(0, 0)) << fsck.output;
}

// Nor to compare it with its source, when there is nothing to repair.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(FullCacheReadTest, FsckComparesACacheOnAFullDiskWithItsSource) {
  ASSERT_NO_FATAL_FAILURE(FillCache());
  ASSERT_THAT(mount_->Crash(), IsOk());
  mount_.reset();
  for (std::string repairs : {"-n", "-y"}) {
    std::vector<std::string> argv = {"fsck.dcfs",
                                     repairs,
                                     "--with-source",
                                     "-o",
                                     absl::StrCat("cache_db=", cache_, "/db"),
                                     source_};
    ASSERT_OK_AND_ASSIGN(ProgramRun fsck,
                         RunProgram(kDcfsBinary, argv, Capture::kOutput));
    EXPECT_EQ(fsck.wait_status, W_EXITCODE(0, 0)) << fsck.output;
  }
}

// A check with a little more space before each of its runs.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(FullCacheReadTest, FsckWithLittleSpaceEndsWithAVerdict) {
  ASSERT_NO_FATAL_FAILURE(FillCacheButSpares());
  ASSERT_THAT(mount_->Crash(), IsOk());
  mount_.reset();
  std::vector<std::string> argv = {"fsck.dcfs", "-n", "-o",
                                   absl::StrCat("cache_db=", cache_, "/db"),
                                   source_};
  for (int round = 0; round < kSpares; ++round) {
    ASSERT_NO_FATAL_FAILURE(FreeSpare(round));
    ASSERT_OK_AND_ASSIGN(ProgramRun fsck,
                         RunProgram(kDcfsBinary, argv, Capture::kOutput));
    ASSERT_EQ(fsck.wait_status, W_EXITCODE(0, 0))
        << "round " << round << ": " << fsck.output;
  }
}

// A little more space at a time, and a change at each.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(FullCacheReadTest, AChangeWithLittleSpaceIsRefusedOrMade) {
  ASSERT_NO_FATAL_FAILURE(FillCacheButSpares());
  for (int round = 0; round < kSpares; ++round) {
    ASSERT_NO_FATAL_FAILURE(FreeSpare(round));
    std::string name = absl::StrCat("/new", round);
    absl::Status made = Mkdir(absl::StrCat(mnt_, name));
    ASSERT_THAT(mount_->Alive(), IsOk())
        << "round " << round << ", mkdir: " << made;
    // Refused or not, the source may have it (docs/limitations.md).
    ASSERT_THAT(
        OkIfErrno(BackingUnlinkat(DirFd::kCwd, absl::StrCat(source_, name),
                                  AT_REMOVEDIR),
                  ENOENT),
        IsOk());
  }
}

// The next open after there is space again records what could not be recorded:
// a run that crashes then leaves a cache that is right.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(FullCacheReadTest, WithSpaceAgainWhatWasReadIsRecorded) {
  ASSERT_NO_FATAL_FAILURE(FillCache());
  ASSERT_NO_FATAL_FAILURE(ReadServed("/a"));
  ASSERT_NO_FATAL_FAILURE(FreeCache());
  ASSERT_NO_FATAL_FAILURE(ReadServed("/b"));
  ExpectMovedAtime("/a");
  ExpectMovedAtime("/b");
  ASSERT_THAT(mount_->Crash(), IsOk());
  ASSERT_NO_FATAL_FAILURE(Start());
  ExpectMovedAtime("/a");
  ExpectMovedAtime("/b");
}

// SQLITE_FULL: the start has to write to the database.
constexpr std::string_view kDatabaseIsFull = "database or disk is full";
constexpr CacheDisk kTmpfs = {.fs = "tmpfs",
                              .device = "tmpfs",
                              .options = "size=16m",
                              .refusal = kDatabaseIsFull};
constexpr CacheDisk kExt4 = {.fs = "ext4",
                             .device = "/dev/dcfs-scsi/sda",
                             .options = "",
                             .refusal = kDatabaseIsFull};
constexpr CacheDisk kXfs = {.fs = "xfs",
                            .device = "/dev/dcfs-scsi/sdb",
                            .options = "",
                            .refusal = kDatabaseIsFull};
// btrfs writes a copy of what is written over, so the first step of a start
// finds no room: the log is written over itself (OpenCacheDatabase).
constexpr CacheDisk kBtrfs = {
    .fs = "btrfs",
    .device = "/dev/dcfs-scsi/sdc",
    .options = "",
    .refusal = "No space left on device; the log of the cache database "};

std::string FsName(const ::testing::TestParamInfo<CacheDisk> &disk) {
  return std::string(disk.param.fs);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(CacheOn, FullCacheReadTest,
                         ::testing::Values(kTmpfs, kExt4, kXfs, kBtrfs),
                         FsName);

}  // namespace
}  // namespace dcfs
