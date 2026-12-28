// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What was there before dcfs is served as the backing filesystem has it, inode
// numbers included. What is made through dcfs (directories, files, a FIFO,
// symlinks, a hard link) is on the backing filesystem and in the cache. The two
// trees list alike, and the served one is listed with no read of the disk,
// before and after a restart. One test: its run is traced too
// (trace_create_test).
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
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
#include "bedrock/backing_syscalls.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/tree_listing.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Gt;
using ::testing::SizeIs;

constexpr std::string_view kMnt = "/mnt";
// chosen: the mode of files that anyone may read.
constexpr mode_t kFileMode = 0644;

// What f1 holds: a page, which no filesystem keeps in the inode.
std::string Text() {
  constexpr size_t kPage = 4096;
  std::string text(kPage, 'x');
  return text;
}

std::string Mnt(std::string_view name) { return absl::StrCat(kMnt, "/", name); }

absl::StatusOr<struct stat> Stat(const std::string &path) {
  return BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW);
}

class CreateTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_THAT(Mkdir(source_), IsOk());
    ASSERT_THAT(MakeOldTree(), IsOk());
    ASSERT_THAT(CountInto(daemon_.counters), IsOk());
    ASSERT_THAT(Start(), IsOk());
  }

  void TearDown() override {
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
  }

  absl::Status Start() {
    ASSIGN_OR_RETURN(mount_, StartDcfsMount({.source = source_,
                                             .mountpoint = std::string(kMnt),
                                             .cache_db = "/cache/dcfs.db"}));
    ASSIGN_OR_RETURN(daemon_.pid, mount_->Running());
    return absl::OkStatus();
  }

  std::string Src(std::string_view name) const {
    return absl::StrCat(source_, "/", name);
  }

  // What dcfs did not make: three levels of directories, one of them empty,
  // with files, a symlink and two names of one file.
  absl::Status MakeOldTree() const {
    for (std::string_view name : {"old", "old/d", "old/d/d", "old/empty"}) {
      RETURN_IF_ERROR(Mkdir(Src(name)));
    }
    for (std::string_view name : {"old/f", "old/d/f", "old/d/d/f"}) {
      RETURN_IF_ERROR(WriteFile(Src(name), name));
    }
    RETURN_IF_ERROR(BackingSymlinkat("d/f", DirFd::kCwd, Src("old/l")));
    return BackingLinkat(DirFd::kCwd, Src("old/f"), DirFd::kCwd, Src("old/fh"),
                         0);
  }

  // Listed through dcfs first, from an empty cache.
  void ExpectOldTreeServed() const {
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> served, Listing(kMnt));
    // The root, and what MakeOldTree makes.
    constexpr int kEntries = 10;
    EXPECT_THAT(served, SizeIs(kEntries));
    EXPECT_THAT(Listing(source_), IsOkAndHolds(served));
    EXPECT_THAT(Stat(Mnt("nope")), StatusIs(absl::StatusCode::kNotFound));
  }

  void MakeDirectories() const {
    ASSERT_THAT(Mkdir(Mnt("d1")), IsOk());
    ASSERT_THAT(Mkdir(Mnt("d1/d2")), IsOk());
    ASSERT_OK_AND_ASSIGN(struct stat made, Stat(Src("d1")));
    EXPECT_EQ(made.st_mode, S_IFDIR | 0755);
    EXPECT_THAT(Mkdir(Mnt("d1")), StatusIs(absl::StatusCode::kAlreadyExists));
    EXPECT_THAT(Mkdir(Mnt("nope/x")), StatusIs(absl::StatusCode::kNotFound));
  }

  void MakeFiles() const {
    ASSERT_THAT(WriteFile(Mnt("f1"), Text()), IsOk());
    ASSERT_OK_AND_ASSIGN(struct stat served, Stat(Mnt("f1")));
    EXPECT_EQ(served.st_size, Text().size());
    EXPECT_THAT(BackingOpenat(DirFd::kCwd, Mnt("f1"),
                              O_WRONLY | O_CREAT | O_EXCL | O_TRUNC, kFileMode),
                StatusIs(absl::StatusCode::kAlreadyExists));
    EXPECT_THAT(ReadFileToString(Src("f1")), IsOkAndHolds(Text()));
    ASSERT_THAT(WriteFile(Mnt("f2")), IsOk());
    ASSERT_THAT(BackingMknodat(DirFd::kCwd, Mnt("p1"), S_IFIFO | kFileMode, 0),
                IsOk());
    ASSERT_OK_AND_ASSIGN(struct stat fifo, Stat(Src("p1")));
    EXPECT_EQ(fifo.st_mode, S_IFIFO | kFileMode);
  }

  void MakeLinks() const {
    ASSERT_THAT(BackingSymlinkat("f1", DirFd::kCwd, Mnt("l1")), IsOk());
    ASSERT_THAT(BackingSymlinkat("nowhere", DirFd::kCwd, Mnt("l2")), IsOk());
    EXPECT_THAT(syscalls::readlink(Src("l1")), IsOkAndHolds("f1"));
    EXPECT_THAT(syscalls::readlink(Src("l2")), IsOkAndHolds("nowhere"));
    ASSERT_THAT(
        BackingLinkat(DirFd::kCwd, Mnt("f1"), DirFd::kCwd, Mnt("f1h"), 0),
        IsOk());
    ASSERT_OK_AND_ASSIGN(struct stat link, Stat(Src("f1h")));
    ASSERT_OK_AND_ASSIGN(struct stat linked, Stat(Src("f1")));
    EXPECT_EQ(link.st_ino, linked.st_ino);
    EXPECT_EQ(link.st_nlink, 2);
  }

  // What the mount shows is `listing`, and no part of it is read from the disk
  // once the kernel has dropped what it had.
  void ExpectListedFromTheCache(const std::vector<std::string> &listing) const {
    ASSERT_THAT(DropCachesQuiesced(source_), IsOk());
    ASSERT_THAT(WaitForForgets(daemon_), IsOk());
    ASSERT_OK_AND_ASSIGN(uint64_t before, CostCgroupReadRequests("vdb"));
    EXPECT_THAT(Listing(kMnt), IsOkAndHolds(listing));
    EXPECT_THAT(CostCgroupReadRequests("vdb"), IsOkAndHolds(before));
    // The counter sees a read.
    EXPECT_THAT(ReadFileToString(Src("f1")), IsOkAndHolds(Text()));
    EXPECT_THAT(CostCgroupReadRequests("vdb"), IsOkAndHolds(Gt(before)));
  }

  std::string source_ = absl::StrCat(TestTmp(), "/src");
  DaemonCounters daemon_ = {.counters = "/tmp/counters",
                            .mount = std::string(kMnt)};
  std::unique_ptr<DaemonMount> absl_nullable mount_;
};

TEST_F(CreateTest, WhatIsMadeIsOnTheBackingAndInTheCache) {
  ASSERT_NO_FATAL_FAILURE(ExpectOldTreeServed());
  ASSERT_NO_FATAL_FAILURE(MakeDirectories());
  ASSERT_NO_FATAL_FAILURE(MakeFiles());
  ASSERT_NO_FATAL_FAILURE(MakeLinks());

  ASSERT_OK_AND_ASSIGN(std::vector<std::string> listing, Listing(source_));
  // The old tree and d1, d1/d2, f1, f1h, f2, l1, l2 and p1.
  constexpr int kEntries = 18;
  EXPECT_THAT(listing, SizeIs(kEntries));
  EXPECT_THAT(Listing(kMnt), IsOkAndHolds(listing));
  ASSERT_NO_FATAL_FAILURE(ExpectListedFromTheCache(listing));

  ASSERT_THAT(StopDcfsMount(*mount_, kMnt), IsOk());
  mount_.reset();
  ASSERT_THAT(Start(), IsOk());
  ExpectListedFromTheCache(listing);
}

}  // namespace
}  // namespace dcfs
