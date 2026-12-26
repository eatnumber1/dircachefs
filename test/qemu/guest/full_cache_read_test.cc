// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Reading files while the disk of the cache is full (row F3122,
// formal/full_cache.tla). The source can open and read them, so dcfs does too,
// though it cannot record that they are open. The kernel reads an open file
// without asking dcfs and the source moves its access time, so what the cache
// says of that time is then wrong: a stat gives the source's, while the file is
// open, after it, and in the next run, however this one ended.

#include <fcntl.h>
#include <sys/stat.h>  // IWYU pragma: keep (struct stat)

#include <array>
#include <cerrno>
#include <cstddef>
#include <ctime>
#include <memory>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

constexpr std::string_view kContents = "contents\n";
// Before the files' change times, so that relatime moves it at the first read.
constexpr time_t kOldAtime = 1000;

absl::StatusOr<absl::Time> AtimeOf(const std::string &path) {
  ASSIGN_OR_RETURN(struct stat st, BackingFstatat(DirFd::kCwd, path, 0));
  return absl::TimeFromTimespec(st.st_atim);
}

class FullCacheReadTest : public ::testing::Test {
 protected:
  void SetUp() override {
    for (const std::string &dir : {source_, mnt_, cache_}) {
      ASSERT_THAT(Mkdir(dir), IsOk());
    }
    // A tmpfs, which gives a freed block back at once.
    ASSERT_THAT(BackingMount("tmpfs", cache_, "tmpfs", 0, "size=16m"), IsOk());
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
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
    mount_.reset();
    EXPECT_THAT(BackingUmount2(cache_, 0), IsOk());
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
        mount_, DcfsMount::Start({.source = source_,
                                  .mountpoint = mnt_,
                                  .cache_db = absl::StrCat(cache_, "/db")}));
  }

  // Every block of the cache's disk, the last ones by ever smaller writes.
  void FillCache() {
    constexpr size_t kChunk = size_t{1} << 20;
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor fill,
        BackingOpenat(DirFd::kCwd, filler_, O_WRONLY | O_CREAT | O_EXCL, 0600));
    std::string chunk(kChunk, 'f');
    while (!chunk.empty()) {
      if (!BackingWrite(fill, chunk.data(), chunk.size()).ok()) {
        chunk.resize(chunk.size() / 2);
      }
    }
    ExpectCacheIsFull();
  }

  // A change is refused: it has to be recorded before it is made.
  void ExpectCacheIsFull() {
    EXPECT_EQ(StatusToErrno(Mkdir(absl::StrCat(mnt_, "/new"))), ENOSPC);
  }

  void FreeCache() {
    ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, filler_, 0), IsOk());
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
  absl_nullable std::unique_ptr<DcfsMount> mount_;
};

TEST_F(FullCacheReadTest, AFileIsOpenedAndReadAndItsAccessTimeIsTheSources) {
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

TEST_F(FullCacheReadTest, ARunAfterACrashHasTheAccessTime) {
  ASSERT_NO_FATAL_FAILURE(FillCache());
  ASSERT_NO_FATAL_FAILURE(ReadServed("/a"));
  ASSERT_THAT(mount_->Crash(), IsOk());
  ASSERT_NO_FATAL_FAILURE(FreeCache());
  ASSERT_NO_FATAL_FAILURE(Start());
  ExpectMovedAtime("/a");
}

TEST_F(FullCacheReadTest, ARunAfterAnUnmountHasTheAccessTime) {
  ASSERT_NO_FATAL_FAILURE(FillCache());
  ASSERT_NO_FATAL_FAILURE(ReadServed("/a"));
  ASSERT_THAT(mount_->Unmount(), IsOk());
  ASSERT_NO_FATAL_FAILURE(FreeCache());
  ASSERT_NO_FATAL_FAILURE(Start());
  ExpectMovedAtime("/a");
}

// The next open after there is space again records what could not be recorded:
// a run that crashes then leaves a cache that is right.
TEST_F(FullCacheReadTest, WithSpaceAgainWhatWasReadIsRecorded) {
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

}  // namespace
}  // namespace dcfs
