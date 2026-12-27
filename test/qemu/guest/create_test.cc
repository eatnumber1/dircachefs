// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What is made through dcfs (directories, files, a FIFO, symlinks, a hard
// link) is on the backing filesystem and in the cache: the two trees list
// alike, and the served one is listed with no read of the disk, before and
// after a restart. One test: its run is traced too (trace_create_test).
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <csignal>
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
#include "absl/strings/str_format.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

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

// `path`, a symlink's own and not its target's, as a listing shows it.
absl::StatusOr<std::string> Entry(const std::string &path) {
  ASSIGN_OR_RETURN(struct stat st,
                   BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW));
  std::string target;
  if (S_ISLNK(st.st_mode)) {
    ASSIGN_OR_RETURN(target, syscalls::readlink(path));
  }
  return absl::StrFormat("%d %o links=%d %d:%d size=%d -> '%s'", st.st_ino,
                         st.st_mode, st.st_nlink, st.st_uid, st.st_gid,
                         st.st_size, target);
}

// Each path below `root` with its Entry, and the root's own.
absl::StatusOr<std::vector<std::string>> Listing(std::string_view root) {
  ASSIGN_OR_RETURN(std::string own, Entry(std::string(root)));
  std::vector<std::string> listing = {own};
  ASSIGN_OR_RETURN(std::vector<std::string> paths, ListTree(root));
  for (const std::string &path : paths) {
    ASSIGN_OR_RETURN(std::string entry, Entry(path));
    listing.push_back(absl::StrCat(path.substr(root.size()), " ", entry));
  }
  return listing;
}

absl::StatusOr<struct stat> Stat(const std::string &path) {
  return BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW);
}

class CreateTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_THAT(Mkdir(source_), IsOk());
    // A directory that dcfs did not make.
    ASSERT_THAT(Mkdir(Src("old")), IsOk());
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

  // A SIGTERM ends the daemon, which leaves its mount, dead.
  absl::Status Restart() {
    RETURN_IF_ERROR(syscalls::kill(daemon_.pid, SIGTERM));
    ASSIGN_OR_RETURN(int wait_status, mount_->Reap());
    mount_.reset();
    if (wait_status != 0) {
      return InternalErrorBuilder()
             << "the daemon ended with wait status " << wait_status;
    }
    RETURN_IF_ERROR(BackingUmount2(kMnt, 0));
    return Start();
  }

  std::string Src(std::string_view name) const {
    return absl::StrCat(source_, "/", name);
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
  ASSERT_NO_FATAL_FAILURE(MakeDirectories());
  ASSERT_NO_FATAL_FAILURE(MakeFiles());
  ASSERT_NO_FATAL_FAILURE(MakeLinks());

  ASSERT_OK_AND_ASSIGN(std::vector<std::string> listing, Listing(source_));
  // The root, d1, d1/d2, f1, f1h, f2, l1, l2, old and p1.
  constexpr int kEntries = 10;
  EXPECT_THAT(listing, SizeIs(kEntries));
  EXPECT_THAT(Listing(kMnt), IsOkAndHolds(listing));
  ASSERT_NO_FATAL_FAILURE(ExpectListedFromTheCache(listing));

  ASSERT_THAT(Restart(), IsOk());
  ExpectListedFromTheCache(listing);
}

}  // namespace
}  // namespace dcfs
