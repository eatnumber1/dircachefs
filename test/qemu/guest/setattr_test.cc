// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a chmod, chown, truncate or utimensat through dcfs does is on the
// backing filesystem, and the new attributes are served from the cache with no
// read of the disk, before and after a restart. So are the times and xattrs of
// a FIFO and of a symlink, which have no descriptor that takes them. One test:
// its run is traced too (trace_setattr_test).
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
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
#include "absl/strings/str_format.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/shown_xattrs.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAreArray;
using ::testing::Gt;
using ::testing::IsEmpty;
using ::testing::SizeIs;

constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kContent = "Hello, dcfs setattr test content";
// chosen: an xattr that the kernel allows on a FIFO and a symlink too.
constexpr std::string_view kXattr = "trusted.dcfs";
// chosen: no whole second, so that a time cut to one is seen.
constexpr absl::Time kExactTime =
    absl::FromUnixNanos(1'000'000'000'123'456'789);
// chown(2)'s "leave it as it is", for an owner and for a group.
constexpr uid_t kUnchanged = ~uid_t{0};
// Each object of the tree, sorted.
constexpr std::array<std::string_view, 5> kNames = {"d1", "empty", "f1", "l1",
                                                    "p1"};

std::string Mnt(std::string_view name) { return absl::StrCat(kMnt, "/", name); }

// `path`'s own, a symlink's too.
absl::StatusOr<struct stat> Stat(const std::string &path) {
  return BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW);
}

absl::StatusOr<std::string> Attributes(const std::string &path) {
  ASSIGN_OR_RETURN(struct stat st, Stat(path));
  return absl::StrFormat("%o %d:%d size=%d mtime=%d ctime=%d", st.st_mode,
                         st.st_uid, st.st_gid, st.st_size,
                         absl::ToUnixNanos(absl::TimeFromTimespec(st.st_mtim)),
                         absl::ToUnixNanos(absl::TimeFromTimespec(st.st_ctim)));
}

absl::StatusOr<absl::Time> MtimeOf(const std::string &path) {
  ASSIGN_OR_RETURN(struct stat st, Stat(path));
  return absl::TimeFromTimespec(st.st_mtim);
}

absl::Status SetTimes(const std::string &path, absl::Time time) {
  struct timespec times[2] = {absl::ToTimespec(time), absl::ToTimespec(time)};
  return BackingUtimensat(DirFd::kCwd, path, times, AT_SYMLINK_NOFOLLOW);
}

absl::Status Chown(const std::string &path, uid_t uid, gid_t gid) {
  return BackingFchownat(DirFd::kCwd, path, uid, gid, AT_SYMLINK_NOFOLLOW);
}

// A descriptor of a FIFO or a symlink itself. The kernel takes an xattr call
// on its ProcFdPath.
absl::StatusOr<FileDescriptor> OpenItself(const std::string &path) {
  return BackingOpenat(DirFd::kCwd, path, O_PATH | O_NOFOLLOW);
}

class SetattrTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_THAT(Mkdir(source_), IsOk());
    ASSERT_THAT(WriteFile(Src("f1"), kContent), IsOk());
    ASSERT_THAT(Mkdir(Src("d1")), IsOk());
    ASSERT_THAT(Mkdir(Src("empty")), IsOk());
    ASSERT_THAT(BackingSymlinkat("f1", DirFd::kCwd, Src("l1")), IsOk());
    ASSERT_THAT(BackingMknodat(DirFd::kCwd, Src("p1"), S_IFIFO | 0644, 0),
                IsOk());
    ASSERT_THAT(WriteFile(page_, std::string(kPage, 'x')), IsOk());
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

  // The mount shows `attributes` of `name`, and no part of them is read from
  // the disk once the kernel has dropped what it had.
  void ExpectCached(std::string_view name,
                    const std::string &attributes) const {
    ASSERT_THAT(DropCachesQuiesced(source_), IsOk());
    ASSERT_THAT(WaitForForgets(daemon_), IsOk());
    ASSERT_OK_AND_ASSIGN(uint64_t before, CostCgroupReadRequests("vdb"));
    EXPECT_THAT(Attributes(Mnt(name)), IsOkAndHolds(attributes)) << name;
    EXPECT_THAT(CostCgroupReadRequests("vdb"), IsOkAndHolds(before)) << name;
  }

  // The mount shows what the backing filesystem has, from the cache too.
  void ExpectChangedOnBoth(std::string_view name) const {
    ASSERT_OK_AND_ASSIGN(std::string backing, Attributes(Src(name)));
    EXPECT_THAT(Attributes(Mnt(name)), IsOkAndHolds(backing)) << name;
    ExpectCached(name, backing);
  }

  // The same of the whole tree, whose names are listed first.
  void ExpectTreeCached(const std::vector<std::string> &attributes) const {
    ASSERT_THAT(DropCachesQuiesced(source_), IsOk());
    ASSERT_THAT(WaitForForgets(daemon_), IsOk());
    ASSERT_OK_AND_ASSIGN(uint64_t before, CostCgroupReadRequests("vdb"));
    EXPECT_THAT(ListDirectory(kMnt), IsOkAndHolds(ElementsAreArray(kNames)));
    EXPECT_THAT(ListDirectory(Mnt("d1")), IsOkAndHolds(IsEmpty()));
    for (size_t i = 0; i < kNames.size(); ++i) {
      EXPECT_THAT(Attributes(Mnt(kNames[i])), IsOkAndHolds(attributes[i]))
          << kNames[i];
    }
    EXPECT_THAT(CostCgroupReadRequests("vdb"), IsOkAndHolds(before));
    // The counter sees a read.
    EXPECT_THAT(ReadFileToString(page_), IsOk());
    EXPECT_THAT(CostCgroupReadRequests("vdb"), IsOkAndHolds(Gt(before)));
  }

  void ChangeModes() const {
    struct Case {
      std::string_view name;
      mode_t mode;
    };
    for (const Case &c : std::vector<Case>{{.name = "f1", .mode = 0640},
                                           {.name = "d1", .mode = 0750},
                                           {.name = "p1", .mode = 0600}}) {
      ASSERT_THAT(BackingFchmodat(DirFd::kCwd, Mnt(c.name), c.mode, 0), IsOk());
      ASSERT_OK_AND_ASSIGN(struct stat changed, Stat(Src(c.name)));
      EXPECT_EQ(changed.st_mode & ALLPERMS, c.mode) << c.name;
      ExpectChangedOnBoth(c.name);
    }
    // No filesystem changes a symlink's own mode.
    ASSERT_OK_AND_ASSIGN(std::string target, Attributes(Src("f1")));
    EXPECT_EQ(StatusToErrno(BackingFchmodat(DirFd::kCwd, Mnt("l1"), 0600,
                                            AT_SYMLINK_NOFOLLOW)),
              EOPNOTSUPP);
    EXPECT_THAT(Attributes(Src("f1")), IsOkAndHolds(target));
  }

  void ChangeOwner() const {
    // chosen: an owner and a group that are not root's.
    constexpr uid_t kUser = 1000;
    ASSERT_THAT(Chown(Mnt("f1"), kUser, kUser), IsOk());
    ASSERT_OK_AND_ASSIGN(struct stat owned, Stat(Src("f1")));
    EXPECT_EQ(owned.st_uid, kUser);
    EXPECT_EQ(owned.st_gid, kUser);
    ExpectChangedOnBoth("f1");

    // A chown to no owner and no group changes the ctime alone. The kernel
    // stamps with a clock that moves once in a tick, which is 10 ms at most:
    // time is the subject, and no event tells that it has moved.
    // chosen: two of the longest ticks.
    constexpr absl::Duration kTwoTicks = absl::Milliseconds(20);
    absl::SleepFor(kTwoTicks);
    ASSERT_THAT(Chown(Mnt("f1"), kUnchanged, kUnchanged), IsOk());
    ASSERT_OK_AND_ASSIGN(struct stat same, Stat(Src("f1")));
    EXPECT_EQ(same.st_uid, kUser);
    EXPECT_GT(absl::TimeFromTimespec(same.st_ctim),
              absl::TimeFromTimespec(owned.st_ctim));
    ExpectChangedOnBoth("f1");
  }

  // truncate(2), as an NFS client's: no open comes before it.
  void ChangeSize() const {
    ASSERT_THAT(BackingTruncate(Mnt("f1"), 3), IsOk());
    EXPECT_THAT(FileSize(Src("f1")), IsOkAndHolds(3));
    ExpectChangedOnBoth("f1");
    EXPECT_THAT(ReadFileToString(Mnt("f1")),
                IsOkAndHolds(kContent.substr(0, 3)));

    ASSERT_THAT(BackingTruncate(Mnt("f1"), kGrown), IsOk());
    EXPECT_THAT(FileSize(Src("f1")), IsOkAndHolds(kGrown));
    ExpectChangedOnBoth("f1");
    EXPECT_EQ(StatusToErrno(BackingTruncate(Mnt("d1"), 0)), EISDIR);
  }

  void ChangeTimes() const {
    ASSERT_THAT(SetTimes(Mnt("f1"), absl::UnixEpoch()), IsOk());
    EXPECT_THAT(MtimeOf(Src("f1")), IsOkAndHolds(absl::UnixEpoch()));
    ExpectChangedOnBoth("f1");

    struct timespec now[2] = {{.tv_sec = 0, .tv_nsec = UTIME_NOW},
                              {.tv_sec = 0, .tv_nsec = UTIME_NOW}};
    ASSERT_THAT(BackingUtimensat(DirFd::kCwd, Mnt("f1"), now, 0), IsOk());
    EXPECT_THAT(MtimeOf(Src("f1")), IsOkAndHolds(Gt(kExactTime)));
    ExpectChangedOnBoth("f1");

    for (std::string_view name : {"f1", "p1", "l1"}) {
      ASSERT_THAT(SetTimes(Mnt(name), kExactTime), IsOk()) << name;
      EXPECT_THAT(MtimeOf(Src(name)), IsOkAndHolds(kExactTime)) << name;
      ExpectChangedOnBoth(name);
    }
  }

  void ChangeXattrs(std::string_view name) const {
    std::vector<uint8_t> value = {'o', 'p', 'a', 't', 'h'};
    ASSERT_OK_AND_ASSIGN(FileDescriptor served, OpenItself(Mnt(name)));
    ASSERT_OK_AND_ASSIGN(FileDescriptor backing, OpenItself(Src(name)));
    ASSERT_THAT(BackingSetxattr(ProcFdPath(served), kXattr, value, 0), IsOk());
    EXPECT_THAT(XattrOf(ProcFdPath(backing), kXattr), IsOkAndHolds(value));
    EXPECT_THAT(XattrOf(ProcFdPath(served), kXattr), IsOkAndHolds(value));

    ASSERT_THAT(BackingRemovexattr(ProcFdPath(served), kXattr), IsOk());
    for (const FileDescriptor *absl_nonnull file : {&backing, &served}) {
      EXPECT_EQ(StatusToErrno(XattrOf(ProcFdPath(*file), kXattr).status()),
                ENODATA)
          << name;
    }
  }

  static constexpr off_t kGrown = 100;
  static constexpr size_t kPage = 4096;

  std::string source_ = absl::StrCat(TestTmp(), "/src");
  // On the same disk, unknown to dcfs. A page is not kept in the inode.
  std::string page_ = absl::StrCat(TestTmp(), "/page");
  DaemonCounters daemon_ = {.counters = "/tmp/counters",
                            .mount = std::string(kMnt)};
  std::unique_ptr<DaemonMount> absl_nullable mount_;
};

TEST_F(SetattrTest, WhatIsChangedIsOnTheBackingAndInTheCache) {
  ASSERT_NO_FATAL_FAILURE(ChangeModes());
  ASSERT_NO_FATAL_FAILURE(ChangeOwner());
  ASSERT_NO_FATAL_FAILURE(ChangeSize());
  ASSERT_NO_FATAL_FAILURE(ChangeTimes());
  for (std::string_view name : {"p1", "l1"}) {
    ASSERT_NO_FATAL_FAILURE(ChangeXattrs(name));
  }

  std::vector<std::string> changed;
  for (std::string_view name : kNames) {
    ASSERT_OK_AND_ASSIGN(changed.emplace_back(), Attributes(Src(name)));
  }
  EXPECT_THAT(ListTree(kMnt), IsOkAndHolds(SizeIs(kNames.size())));
  ASSERT_NO_FATAL_FAILURE(ExpectTreeCached(changed));
  ASSERT_THAT(StopDcfsMount(*mount_, kMnt), IsOk());
  mount_.reset();
  ASSERT_THAT(Start(), IsOk());
  ExpectTreeCached(changed);
}

}  // namespace
}  // namespace dcfs
