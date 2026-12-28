// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What an unlink, a rmdir or a rename through dcfs does is on the backing
// filesystem, and the tree after it is served from the cache with no read of
// the disk: the names that are gone too, and also after a call that failed. A
// removed object's handle is stale once nobody has it open. One test: its run
// is traced too (trace_rename_test).

// include-cleaner has ESTALE from here, not from <cerrno>.
#include <asm-generic/errno.h>
#include <fcntl.h>
// include-cleaner looks for RENAME_EXCHANGE in <stdio.h>, not <cstdio>.
#include <stdio.h>  // NOLINT(modernize-deprecated-headers)
#include <sys/stat.h>
#include <sys/types.h>

#include <cerrno>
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
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/error_lines.h"
#include "test/qemu/guest/exported_handle.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/tree_listing.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;
using ::testing::Gt;

constexpr std::string_view kMnt = "/mnt";

std::string Mnt(std::string_view name) { return absl::StrCat(kMnt, "/", name); }

// `path`'s own, a symlink's too.
absl::StatusOr<struct stat> Stat(const std::string &path) {
  return BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW);
}

absl::StatusOr<ino_t> InodeOf(const std::string &path) {
  ASSIGN_OR_RETURN(struct stat st, Stat(path));
  return st.st_ino;
}

int ErrorOfStat(const std::string &path) {
  return StatusToErrno(Stat(path).status());
}

absl::Status Remove(const std::string &path, int flags = 0) {
  return BackingUnlinkat(DirFd::kCwd, path, flags);
}

absl::Status Rename(const std::string &from, const std::string &to,
                    unsigned int flags = 0) {
  return BackingRenameat2(DirFd::kCwd, from, DirFd::kCwd, to, flags);
}

class RenameTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_THAT(Mkdir(source_), IsOk());
    for (std::string_view name :
         {"d1", "d1/sub1", "dA", "dempty", "dsrc", "e1", "n1"}) {
      ASSERT_THAT(Mkdir(Src(name)), IsOk());
    }
    // Each file's name is its contents.
    for (std::string_view name :
         {"d1/a", "d1/b", "d1/sub1/c", "dsrc/child", "ex_a", "ex_b", "f1", "f2",
          "f3", "n1/x", "nr_a", "nr_b", "r1", "r2", "r3", "r4"}) {
      ASSERT_THAT(WriteFile(Src(name), name), IsOk());
    }
    ASSERT_THAT(BackingSymlinkat("a", DirFd::kCwd, Src("d1/la")), IsOk());
    ASSERT_THAT(WriteFile(page_, std::string(kPage, 'x')), IsOk());
    ASSERT_THAT(CountInto(daemon_.counters), IsOk());
    ASSERT_THAT(Start(), IsOk());
    // The cache has all of it from here on.
    ASSERT_THAT(Listing(kMnt), IsOk());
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

  // The mount has the backing filesystem's tree, and none of `gone`. No part of
  // that is read from the disk once the kernel has dropped what it had. The
  // lookups come first: after a listing the kernel could answer them.
  void ExpectCached(const std::vector<std::string> &gone) const {
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> backing, Listing(source_));
    ASSERT_THAT(DropCachesQuiesced(source_), IsOk());
    ASSERT_THAT(WaitForForgets(daemon_), IsOk());
    ASSERT_OK_AND_ASSIGN(uint64_t before, CostCgroupReadRequests("vdb"));
    for (const std::string &name : gone) {
      EXPECT_EQ(ErrorOfStat(Mnt(name)), ENOENT) << name;
    }
    EXPECT_THAT(Listing(kMnt), IsOkAndHolds(backing));
    EXPECT_THAT(CostCgroupReadRequests("vdb"), IsOkAndHolds(before));
  }

  void ExpectGone(const std::string &name) const {
    EXPECT_EQ(ErrorOfStat(Src(name)), ENOENT) << name;
    ExpectCached({name});
  }

  // What the object that `handle` opens through the mount gives: ESTALE once
  // dcfs has dropped its row.
  static int ErrorOfOpen(const ExportedHandle &handle) {
    absl::StatusOr<FileDescriptor> mount =
        BackingOpenat(DirFd::kCwd, kMnt, O_RDONLY | O_DIRECTORY);
    if (!mount.ok()) return StatusToErrno(mount.status());
    return StatusToErrno(
        BackingOpenByHandleAt(*mount, handle.get(), O_RDONLY).status());
  }

  void RemoveFiles() const {
    ASSERT_THAT(Remove(Mnt("f1")), IsOk());
    ExpectGone("f1");

    ASSERT_THAT(
        BackingLinkat(DirFd::kCwd, Mnt("f2"), DirFd::kCwd, Mnt("f2h"), 0),
        IsOk());
    ASSERT_THAT(Remove(Mnt("f2h")), IsOk());
    ASSERT_OK_AND_ASSIGN(struct stat left, Stat(Src("f2")));
    EXPECT_EQ(left.st_nlink, 1);
    ExpectGone("f2h");
  }

  // The row outlives the last link for as long as the file is open.
  void RemoveAnOpenFile() const {
    ASSERT_OK_AND_ASSIGN(std::string log, mount_->Log());
    ASSERT_OK_AND_ASSIGN(ExportedHandle handle, ExportedHandle::Of(Mnt("f3")));
    ASSERT_OK_AND_ASSIGN(FileDescriptor open,
                         BackingOpenat(DirFd::kCwd, Mnt("f3"), O_RDONLY));
    ASSERT_THAT(Remove(Mnt("f3")), IsOk());
    EXPECT_THAT(ReadAllFromBacking(open), IsOkAndHolds("f3"));
    for (const std::string &path : {Mnt("f3"), Src("f3")}) {
      EXPECT_EQ(ErrorOfStat(path), ENOENT) << path;
    }
    ASSERT_THAT(open.Close(), IsOk());
    ASSERT_THAT(WaitForReleases(daemon_), IsOk());
    EXPECT_EQ(ErrorOfOpen(handle), ESTALE);
    ASSERT_OK_AND_ASSIGN(std::string log_after, mount_->Log());
    EXPECT_EQ(ErrorLines(log_after), ErrorLines(log));
    ExpectGone("f3");
  }

  void RemoveDirectories() const {
    ASSERT_OK_AND_ASSIGN(ExportedHandle handle, ExportedHandle::Of(Mnt("e1")));
    ASSERT_THAT(Remove(Mnt("e1"), AT_REMOVEDIR), IsOk());
    ExpectGone("e1");
    EXPECT_EQ(ErrorOfOpen(handle), ESTALE);

    EXPECT_EQ(StatusToErrno(Remove(Mnt("n1"), AT_REMOVEDIR)), ENOTEMPTY);
    // By the entry that the kernel still has.
    EXPECT_THAT(ListDirectory(Mnt("n1")), IsOkAndHolds(ElementsAre("x")));
    EXPECT_THAT(ReadFileToString(Src("n1/x")), IsOkAndHolds("n1/x"));
    ExpectCached({});

    EXPECT_EQ(StatusToErrno(Remove(Mnt("nonexistent"), AT_REMOVEDIR)), ENOENT);
  }

  // `from` is at `to` afterwards, the same object.
  void Move(const std::string &from, const std::string &to) const {
    ASSERT_OK_AND_ASSIGN(ino_t inode, InodeOf(Src(from)));
    ASSERT_THAT(Rename(Mnt(from), Mnt(to)), IsOk()) << from;
    EXPECT_THAT(InodeOf(Src(to)), IsOkAndHolds(inode)) << from;
    ExpectGone(from);
  }

  // The same, over an object that has no other link and that nobody has open.
  void MoveOver(const std::string &from, const std::string &to) const {
    ASSERT_OK_AND_ASSIGN(ExportedHandle replaced, ExportedHandle::Of(Mnt(to)));
    ASSERT_NO_FATAL_FAILURE(Move(from, to));
    EXPECT_EQ(ErrorOfOpen(replaced), ESTALE) << to;
  }

  void MoveFiles() const {
    ASSERT_NO_FATAL_FAILURE(Move("r1", "r1b"));
    ASSERT_NO_FATAL_FAILURE(Move("r2", "dA/r2"));
    ASSERT_NO_FATAL_FAILURE(MoveOver("r3", "r4"));
    EXPECT_THAT(ReadFileToString(Src("r4")), IsOkAndHolds("r3"));

    ASSERT_OK_AND_ASSIGN(std::vector<std::string> unmoved, Listing(source_));
    EXPECT_EQ(StatusToErrno(Rename(Mnt("nr_a"), Mnt("nr_b"), RENAME_NOREPLACE)),
              EEXIST);
    EXPECT_THAT(Listing(source_), IsOkAndHolds(unmoved));
    EXPECT_THAT(ReadFileToString(Src("nr_a")), IsOkAndHolds("nr_a"));
    EXPECT_THAT(ReadFileToString(Src("nr_b")), IsOkAndHolds("nr_b"));
    ExpectCached({});
  }

  void ExchangeFiles() const {
    ASSERT_OK_AND_ASSIGN(ino_t a, InodeOf(Src("ex_a")));
    ASSERT_OK_AND_ASSIGN(ino_t b, InodeOf(Src("ex_b")));
    ASSERT_THAT(Rename(Mnt("ex_a"), Mnt("ex_b"), RENAME_EXCHANGE), IsOk());
    EXPECT_THAT(InodeOf(Src("ex_a")), IsOkAndHolds(b));
    EXPECT_THAT(InodeOf(Src("ex_b")), IsOkAndHolds(a));
    EXPECT_THAT(ReadFileToString(Mnt("ex_a")), IsOkAndHolds("ex_b"));
    EXPECT_THAT(ReadFileToString(Mnt("ex_b")), IsOkAndHolds("ex_a"));
    ExpectCached({});
  }

  // Only the directory's own entry moves: what is cached below it comes along.
  void MoveDirectories() const {
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> tree, Listing(Mnt("d1")));
    ASSERT_NO_FATAL_FAILURE(Move("d1", "d2"));
    EXPECT_THAT(Listing(Mnt("d2")), IsOkAndHolds(tree));
    ASSERT_OK_AND_ASSIGN(ino_t moved, InodeOf(Mnt("d2")));
    EXPECT_THAT(InodeOf(Mnt("d2/sub1/..")), IsOkAndHolds(moved));

    ASSERT_NO_FATAL_FAILURE(MoveOver("dsrc", "dempty"));
    EXPECT_THAT(ListDirectory(Mnt("dempty")),
                IsOkAndHolds(ElementsAre("child")));
  }

  static constexpr size_t kPage = 4096;

  std::string source_ = absl::StrCat(TestTmp(), "/src");
  // On the same disk, unknown to dcfs. A page is not kept in the inode.
  std::string page_ = absl::StrCat(TestTmp(), "/page");
  DaemonCounters daemon_ = {.counters = "/tmp/counters",
                            .mount = std::string(kMnt)};
  std::unique_ptr<DaemonMount> absl_nullable mount_;
};

TEST_F(RenameTest, WhatIsRemovedOrMovedIsOnTheBackingAndInTheCache) {
  ASSERT_NO_FATAL_FAILURE(RemoveFiles());
  ASSERT_NO_FATAL_FAILURE(RemoveAnOpenFile());
  ASSERT_NO_FATAL_FAILURE(RemoveDirectories());
  ASSERT_NO_FATAL_FAILURE(MoveFiles());
  ASSERT_NO_FATAL_FAILURE(ExchangeFiles());
  ASSERT_NO_FATAL_FAILURE(MoveDirectories());

  std::vector<std::string> gone = {"d1", "dsrc", "e1", "f1", "f2h",
                                   "f3", "r1",   "r2", "r3"};
  ASSERT_NO_FATAL_FAILURE(ExpectCached(gone));
  // The counter sees a read.
  ASSERT_OK_AND_ASSIGN(uint64_t before, CostCgroupReadRequests("vdb"));
  EXPECT_THAT(ReadFileToString(page_), IsOk());
  EXPECT_THAT(CostCgroupReadRequests("vdb"), IsOkAndHolds(Gt(before)));

  ASSERT_THAT(StopDcfsMount(*mount_, kMnt), IsOk());
  mount_.reset();
  ASSERT_THAT(Start(), IsOk());
  ExpectCached(gone);
}

}  // namespace
}  // namespace dcfs
