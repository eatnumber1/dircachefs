// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// `fsck.dcfs --with-source` (row F3220): over a cache that dcfs left after
// ordinary use it finds nothing, and of a source changed behind dcfs it names
// each difference. It changes neither.
#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/capability.h>
#include <linux/magic.h>
#include <linux/posix_acl.h>
#include <linux/posix_acl_xattr.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/wait.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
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
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep (BTRFS_IOC_*)
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "dcfs/sqlite.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::Not;

// chosen: a target too long for an inode to hold on ext4 (60 bytes).
constexpr size_t kLongTarget = 200;
// chosen: more than a page.
constexpr size_t kManyBytes = 100000;

// fsck(8)'s exit statuses.
constexpr int kNoErrors = 0;
constexpr int kLeftUncorrected = 4;
constexpr int kOperationalError = 8;
constexpr int kUsageError = 16;

absl::Status SetXattr(std::string_view path, std::string_view name,
                      std::string_view value) {
  return BackingSetxattr(path, name, BlobOf(value), 0);
}

// Grants the user 1000 more than `path`'s mode does, by the ACL `name`.
absl::Status SetAcl(std::string_view path, std::string_view name) {
  constexpr auto kNoId = static_cast<uint32_t>(ACL_UNDEFINED_ID);
  constexpr uint32_t kUser = 1000;
  constexpr size_t kEntries = 5;  // chosen: those of the ACL below
  struct {
    posix_acl_xattr_header header;
    std::array<posix_acl_xattr_entry, kEntries> entries;
  } acl = {
      .header = {.a_version = POSIX_ACL_XATTR_VERSION},
      .entries = {{{.e_tag = ACL_USER_OBJ, .e_perm = ACL_READ, .e_id = kNoId},
                   {.e_tag = ACL_USER, .e_perm = ACL_WRITE, .e_id = kUser},
                   {.e_tag = ACL_GROUP_OBJ, .e_perm = 0, .e_id = kNoId},
                   {.e_tag = ACL_MASK, .e_perm = ACL_WRITE, .e_id = kNoId},
                   {.e_tag = ACL_OTHER, .e_perm = 0, .e_id = kNoId}}}};
  return BackingSetxattr(
      path, name, std::bit_cast<std::array<uint8_t, sizeof(acl)>>(acl), 0);
}

// Lets a program that `path` holds open raw sockets.
absl::Status SetCapability(std::string_view path) {
  vfs_cap_data capability = {};
  capability.magic_etc = VFS_CAP_REVISION_2;
  capability.data[0].permitted = 1U << CAP_NET_RAW;
  return BackingSetxattr(
      path, "security.capability",
      std::bit_cast<std::array<uint8_t, sizeof(capability)>>(capability), 0);
}

absl::Status Link(std::string_view from, std::string_view to) {
  return BackingLinkat(DirFd::kCwd, from, DirFd::kCwd, to, 0);
}

absl::Status Append(std::string_view path, std::string_view more) {
  ASSIGN_OR_RETURN(std::string held, ReadFileToString(path));
  return WriteFile(path, absl::StrCat(held, more));
}

// Whether `path` is on the filesystem whose statfs(2) type is `magic`.
absl::StatusOr<bool> IsOn(std::string_view path, unsigned int magic) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY));
  ASSIGN_OR_RETURN(struct statfs sfs, BackingFstatfs(fd));
  return std::cmp_equal(sfs.f_type, magic);
}

absl::Status MakeSubvolume(std::string_view dir, std::string_view name) {
  btrfs_ioctl_vol_args args = {};
  name.copy(args.name, sizeof(args.name) - 1);
  ASSIGN_OR_RETURN(FileDescriptor at,
                   BackingOpenat(DirFd::kCwd, dir, O_RDONLY | O_DIRECTORY));
  return BackingIoctl<BTRFS_IOC_SUBVOL_CREATE>(at, &args).status();
}

absl::StatusOr<absl::Time> AtimeOf(std::string_view path) {
  ASSIGN_OR_RETURN(struct stat st,
                   BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW));
  return absl::TimeFromTimespec(st.st_atim);
}

// The exit status of the check and all it said.
struct Checked {
  int status = 0;
  std::string output;
};

class FsckSourceTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_THAT(Mkdir(root_), IsOk());
    for (const std::string &dir : {src_, mnt_}) {
      ASSERT_THAT(Mkdir(dir), IsOk());
    }
  }

  absl::Status Mount(std::vector<std::string> flags = {}) {
    ASSIGN_OR_RETURN(dcfs_, DcfsMount::Start({.source = src_,
                                              .mountpoint = mnt_,
                                              .cache_db = cache_,
                                              .flags = std::move(flags)}));
    return absl::OkStatus();
  }
  absl::Status Unmount() { return dcfs_->Unmount(); }

  // Has the cache hold all of the source, and no dcfs over it.
  absl::Status CacheAll() {
    RETURN_IF_ERROR(Mount());
    RETURN_IF_ERROR(Snapshot(mnt_).status());
    return Unmount();
  }

  absl::StatusOr<Checked> Check(std::string_view source,
                                std::string_view more_options = "",
                                std::string_view mode = "-n") const {
    std::vector<std::string> argv = {
        "fsck.dcfs",
        "--with-source",
        std::string(mode),
        "-o",
        absl::StrCat("dcfs.cache_db=", cache_, more_options),
        std::string(source)};
    ASSIGN_OR_RETURN(ProgramRun run,
                     RunProgram(kDcfsBinary, argv, Capture::kOutput));
    if (!WIFEXITED(run.wait_status)) {
      return InternalErrorBuilder() << run.output;
    }
    return Checked{.status = WEXITSTATUS(run.wait_status),
                   .output = std::move(run.output)};
  }

  void ExpectNoDifference(std::string_view more_options = "") const {
    ASSERT_OK_AND_ASSIGN(Checked checked, Check(src_, more_options));
    EXPECT_EQ(checked.status, kNoErrors) << checked.output;
    EXPECT_THAT(checked.output, HasSubstr(" 0 differences")) << checked.output;
  }

  // Expects just one difference, `path`'s below the source, said as `how`.
  void ExpectOneDifference(std::string_view path, std::string_view how) const {
    ASSERT_OK_AND_ASSIGN(Checked checked, Check(src_));
    EXPECT_EQ(checked.status, kLeftUncorrected) << checked.output;
    EXPECT_THAT(checked.output,
                AllOf(HasSubstr(absl::StrCat(src_, "/", path, ": ", how)),
                      HasSubstr(" 1 difference,")));
  }

  absl::Status RunSql(std::string_view sql) const {
    sqlite3::ConnectionFactory factory = {.path = cache_, .vfs_name = ""};
    ASSIGN_OR_RETURN(sqlite3::Connection db, factory.Open());
    return db.ExecScript(std::string(sql));
  }

  std::string root_ = absl::StrCat(
      TestTmp(), "/",
      ::testing::UnitTest::GetInstance()->current_test_info()->name());
  std::string src_ = root_ + "/src";
  std::string mnt_ = root_ + "/mnt";
  std::string cache_ = root_ + "/cache.db";
  absl_nullable std::unique_ptr<DcfsMount> dcfs_;
};

// A source that dcfs never saw before, in `dir`.
absl::Status MakeTree(const std::string &dir) {
  RETURN_IF_ERROR(Mkdir(dir + "/d"));
  RETURN_IF_ERROR(Mkdir(dir + "/d/e"));
  for (std::string_view name : {"/a", "/b", "/d/c", "/d/e/f"}) {
    RETURN_IF_ERROR(WriteFile(absl::StrCat(dir, name), name));
  }
  RETURN_IF_ERROR(SetXattr(dir + "/a", "user.old", "one"));
  RETURN_IF_ERROR(SetXattr(dir + "/d", "user.dir", "two"));
  RETURN_IF_ERROR(Link(dir + "/a", dir + "/d/a-again"));
  for (std::string_view name : {"/acl", "/cap", "/cap-written"}) {
    RETURN_IF_ERROR(WriteFile(absl::StrCat(dir, name), name));
  }
  RETURN_IF_ERROR(SetAcl(dir + "/acl", "system.posix_acl_access"));
  RETURN_IF_ERROR(SetAcl(dir + "/d", "system.posix_acl_default"));
  RETURN_IF_ERROR(SetCapability(dir + "/cap"));
  RETURN_IF_ERROR(SetCapability(dir + "/cap-written"));
  RETURN_IF_ERROR(syscalls::symlink("a", dir + "/short"));
  RETURN_IF_ERROR(
      syscalls::symlink(std::string(kLongTarget, 'x'), dir + "/long"));
  return BackingMknodat(DirFd::kCwd, dir + "/fifo", S_IFIFO | S_IRUSR | S_IWUSR,
                        0);
}

// What programs do to a tree, `dir`, and what was once got wrong.
absl::Status UseTree(const std::string &dir) {
  // Removed: a file, one of the names of another, a directory.
  RETURN_IF_ERROR(WriteFile(dir + "/gone", "gone"));
  RETURN_IF_ERROR(syscalls::unlink(dir + "/gone"));
  RETURN_IF_ERROR(Mkdir(dir + "/gone-dir"));
  RETURN_IF_ERROR(syscalls::rmdir(dir + "/gone-dir"));
  RETURN_IF_ERROR(Link(dir + "/b", dir + "/d/b2"));
  RETURN_IF_ERROR(Link(dir + "/b", dir + "/d/b3"));
  RETURN_IF_ERROR(syscalls::unlink(dir + "/b"));
  // Renamed: over a file, over one of the names of another, to elsewhere.
  RETURN_IF_ERROR(WriteFile(dir + "/new", "new"));
  RETURN_IF_ERROR(syscalls::rename(dir + "/new", dir + "/d/c"));
  RETURN_IF_ERROR(WriteFile(dir + "/new2", "new2"));
  RETURN_IF_ERROR(syscalls::rename(dir + "/new2", dir + "/d/b3"));
  RETURN_IF_ERROR(syscalls::rename(dir + "/d/e", dir + "/e"));
  // Xattrs: added, replaced, removed.
  RETURN_IF_ERROR(SetXattr(dir + "/a", "user.new", "three"));
  RETURN_IF_ERROR(SetXattr(dir + "/d", "user.dir", "four"));
  RETURN_IF_ERROR(BackingRemovexattr(dir + "/a", "user.old"));
  // A write removes the capability, and what is made in a directory with a
  // default ACL has one.
  RETURN_IF_ERROR(Append(dir + "/cap-written", "more"));
  RETURN_IF_ERROR(SetCapability(dir + "/a"));
  RETURN_IF_ERROR(WriteFile(dir + "/d/inherits", "an ACL"));
  RETURN_IF_ERROR(Mkdir(dir + "/d/inherits-both"));
  // Attributes.
  RETURN_IF_ERROR(syscalls::chmod(dir + "/a", 0600));
  RETURN_IF_ERROR(syscalls::chmod(dir + "/d", 0700));
  RETURN_IF_ERROR(BackingTruncate(dir + "/d/c", 1));
  RETURN_IF_ERROR(syscalls::symlink("elsewhere", dir + "/made"));
  // Written just before the unmount.
  return Append(dir + "/e/f", std::string(kManyBytes, 'y'));
}

// Changes ACLs of the tree at `dir`: one by a mode, and one that is new.
absl::Status ChangeAcls(const std::string &dir) {
  RETURN_IF_ERROR(syscalls::chmod(dir + "/acl", 0640));
  return SetAcl(dir + "/cap", "system.posix_acl_access");
}

// A false difference is the worst that this check can say.
TEST_F(FsckSourceTest, OrdinaryUseLeavesNoDifference) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(Mount(), IsOk());
  ASSERT_THAT(Snapshot(mnt_), IsOk());
  ASSERT_THAT(UseTree(mnt_), IsOk());
  // XFS shows an ACL as trusted.SGI_ACL_FILE too, of which dcfs keeps the old
  // value (F3223): a difference that is there.
  ASSERT_OK_AND_ASSIGN(bool on_xfs, IsOn(src_, XFS_SUPER_MAGIC));
  if (!on_xfs) ASSERT_THAT(ChangeAcls(mnt_), IsOk());
  ASSERT_THAT(Unmount(), IsOk());
  {
    SCOPED_TRACE("after the use");
    ExpectNoDifference();
  }
  // The dirty rows are carried by this start, and a listing and a read of all
  // follow.
  ASSERT_THAT(CacheAll(), IsOk());
  {
    SCOPED_TRACE("after another mount");
    ExpectNoDifference();
  }
}

// After a crash the next start reads again what was dirty: that is not
// compared, whatever it says, and the rest is.
TEST_F(FsckSourceTest, WhatTheNextStartReadsAgainIsLeftToIt) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(Mount(), IsOk());
  ASSERT_THAT(syscalls::chmod(mnt_ + "/a", 0600), IsOk());
  ASSERT_THAT(dcfs_->Crash(), IsOk());
  ASSERT_THAT(syscalls::chmod(src_ + "/a", 0640), IsOk());
  ExpectNoDifference();
  // Of a file that was only read it reads the attributes again.
  ASSERT_THAT(SetXattr(src_ + "/d/c", "user.new", "x"), IsOk());
  ExpectOneDifference("d/c", "the cache says that there is no xattr user.new");
  // The names of what was changed it looks up again, in any directory.
  ASSERT_THAT(syscalls::unlink(src_ + "/d/a-again"), IsOk());
  ASSERT_OK_AND_ASSIGN(Checked checked, Check(src_));
  EXPECT_THAT(checked.output,
              AllOf(HasSubstr(src_ + "/d: the cache has "),
                    HasSubstr(" 2 differences,"), Not(HasSubstr("a-again"))));
}

TEST_F(FsckSourceTest, ItMovesNoAccessTimeAndChangesNothing) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> before, Snapshot(src_));
  std::vector<std::string> paths = {src_ + "/d", src_ + "/short",
                                    src_ + "/long"};
  // Before their last change, so that a read moves them (relatime).
  for (const std::string &path : paths) {
    constexpr struct timespec old[2] = {{.tv_sec = 1, .tv_nsec = 0},
                                        {.tv_sec = 0, .tv_nsec = UTIME_OMIT}};
    ASSERT_THAT(BackingUtimensat(DirFd::kCwd, path, old, AT_SYMLINK_NOFOLLOW),
                IsOk());
  }
  ASSERT_OK_AND_ASSIGN(Checked checked, Check(src_));
  for (const std::string &path : paths) {
    ASSERT_OK_AND_ASSIGN(absl::Time atime, AtimeOf(path));
    EXPECT_EQ(atime, absl::FromUnixSeconds(1)) << path;
  }
  // The set of the times moved the change times, so there was something to say.
  EXPECT_EQ(checked.status, kLeftUncorrected) << checked.output;
  ASSERT_OK_AND_ASSIGN(Checked again, Check(src_));
  EXPECT_EQ(again.output, checked.output);
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> after, Snapshot(src_));
  EXPECT_EQ(after, before);
  // That listing was a program's, and moved the access time.
  ASSERT_OK_AND_ASSIGN(absl::Time atime, AtimeOf(src_ + "/d"));
  EXPECT_NE(atime, absl::FromUnixSeconds(1));
}

// The directory whose names changed has other times too, so it is another
// difference.
TEST_F(FsckSourceTest, NamesThatDiffer) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(syscalls::unlink(src_ + "/fifo"), IsOk());
  ASSERT_THAT(WriteFile(src_ + "/added", "added"), IsOk());
  ASSERT_THAT(syscalls::rename(src_ + "/d/e/f", src_ + "/b"), IsOk());
  ASSERT_OK_AND_ASSIGN(Checked checked, Check(src_));
  EXPECT_EQ(checked.status, kLeftUncorrected) << checked.output;
  EXPECT_THAT(
      checked.output,
      AllOf(
          HasSubstr(absl::StrCat(
              src_, "/fifo: the cache has this name, and the source does")),
          HasSubstr(absl::StrCat(
              src_, "/added: the cache says that there is no such name")),
          HasSubstr(
              absl::StrCat(src_, "/b: the cache has another object there")),
          HasSubstr(absl::StrCat(
              src_, "/d/e/f: the cache has this name, and the source does"))));
  // The fifo's and what b was.
  EXPECT_THAT(checked.output, HasSubstr(" 2 rows whose object"));
}

TEST_F(FsckSourceTest, AttributesThatDiffer) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(BackingTruncate(src_ + "/d/c", 1), IsOk());
  ExpectOneDifference("d/c", "the cache has size 4, not 1, mtime ");
}

// An object that two names lead to is compared once.
TEST_F(FsckSourceTest, XattrsThatDiffer) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(SetXattr(src_ + "/a", "user.other", "secret-1"), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(BackingRemovexattr(src_ + "/a", "user.old"), IsOk());
  ASSERT_THAT(SetXattr(src_ + "/a", "user.new", "x"), IsOk());
  ASSERT_THAT(SetXattr(src_ + "/a", "user.other", "secret-2"), IsOk());
  ASSERT_OK_AND_ASSIGN(Checked checked, Check(src_));
  EXPECT_EQ(checked.status, kLeftUncorrected) << checked.output;
  EXPECT_THAT(
      checked.output,
      AllOf(HasSubstr("the cache has an xattr user.old, and the source does"),
            HasSubstr("the cache says that there is no xattr user.new"),
            HasSubstr("the cache has another value of the xattr user.other"),
            // These three, and the change time.
            HasSubstr(" 4 differences,"), Not(HasSubstr("secret"))));
}

// No system call changes a symlink's target: only the cache can be wrong.
TEST_F(FsckSourceTest, ATargetThatDiffers) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(RunSql("UPDATE symlinks SET target = CAST('wrong' AS BLOB) "
                     "WHERE target = CAST('a' AS BLOB)"),
              IsOk());
  ExpectOneDifference("short", "the cache has the target wrong, not a");
}

// What dcfs cannot decode it cannot compare, and the check goes on.
TEST_F(FsckSourceTest, ARowThatDcfsNeverWrites) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(RunSql("UPDATE inodes SET mtime_ns = 1000000000 WHERE id = "
                     "(SELECT inode FROM dentries WHERE name = "
                     "CAST('fifo' AS BLOB))"),
              IsOk());
  ASSERT_OK_AND_ASSIGN(Checked checked, Check(src_));
  EXPECT_EQ(checked.status, kLeftUncorrected) << checked.output;
  // Its own line, that of the listing it is in, which cannot be served either,
  // and no more.
  EXPECT_THAT(checked.output,
              AllOf(HasSubstr("/fifo: the cache has what dcfs never writes: "),
                    HasSubstr("/src: the cache has what dcfs never writes: "),
                    HasSubstr("compared 13 objects"),
                    HasSubstr(" 2 differences,"), Not(HasSubstr("Trace"))));
}

// What another mount covers is not cached, and changes as it likes.
TEST_F(FsckSourceTest, BelowAMountpointNothingIsCompared) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(Mount({"mountpoints=d"}), IsOk());
  ASSERT_THAT(Snapshot(mnt_), IsOk());
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_THAT(WriteFile(src_ + "/d/added", "added"), IsOk());
  ASSERT_THAT(syscalls::unlink(src_ + "/d/c"), IsOk());
  ExpectNoDifference(",dcfs.mountpoints=d");
}

// Nor after a crash that leaves the names of the root to the next start.
TEST_F(FsckSourceTest, BelowAMountpointNothingIsComparedAfterACrash) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(Mount(), IsOk());
  ASSERT_THAT(WriteFile(mnt_ + "/new", "new"), IsOk());
  ASSERT_THAT(dcfs_->Crash(), IsOk());
  ASSERT_THAT(BackingTruncate(src_ + "/d/c", 1), IsOk());
  ASSERT_THAT(syscalls::chmod(src_ + "/d", 0700), IsOk());
  ExpectNoDifference(",dcfs.mountpoints=d");
}

// An object with a name below a mountpoint and one outside is served by the
// second, whichever is found first: each of p and q is the mountpoint once.
TEST_F(FsckSourceTest, AnObjectBelowAMountpointAndOutsideIsCompared) {
  for (std::string_view dir : {"/p", "/q"}) {
    ASSERT_THAT(Mkdir(absl::StrCat(src_, dir)), IsOk());
  }
  ASSERT_THAT(WriteFile(src_ + "/p/x", "x"), IsOk());
  ASSERT_THAT(Link(src_ + "/p/x", src_ + "/q/x"), IsOk());
  mode_t mode = S_IRUSR | S_IWUSR;
  for (std::string_view mountpoint : {"p", "q"}) {
    SCOPED_TRACE(mountpoint);
    cache_ = absl::StrCat(root_, "/", mountpoint, ".db");
    ASSERT_THAT(Mount({absl::StrCat("mountpoints=", mountpoint)}), IsOk());
    ASSERT_THAT(Snapshot(mnt_), IsOk());
    ASSERT_THAT(Unmount(), IsOk());
    ASSERT_THAT(syscalls::chmod(src_ + "/p/x", mode), IsOk());
    mode = S_IRUSR;
    ASSERT_OK_AND_ASSIGN(
        Checked checked,
        Check(src_, absl::StrCat(",dcfs.mountpoints=", mountpoint)));
    EXPECT_EQ(checked.status, kLeftUncorrected) << checked.output;
    EXPECT_THAT(checked.output,
                AllOf(HasSubstr(absl::StrCat(mountpoint == "p" ? "/q" : "/p",
                                             "/x: the cache has mode ")),
                      HasSubstr(" 1 difference,")));
  }
}

TEST_F(FsckSourceTest, SubvolumesThatDiffer) {
  ASSERT_OK_AND_ASSIGN(bool on_btrfs, IsOn(src_, BTRFS_SUPER_MAGIC));
  if (!on_btrfs) return;  // No other filesystem has any.
  for (std::string_view name : {"same", "becomes-dir", "made-again"}) {
    ASSERT_THAT(MakeSubvolume(src_, name), IsOk());
  }
  ASSERT_THAT(WriteFile(src_ + "/same/inside", "not cached"), IsOk());
  ASSERT_THAT(Mkdir(src_ + "/becomes-subvolume"), IsOk());
  // Not CacheAll: dcfs opens no subvolume.
  ASSERT_THAT(Mount(), IsOk());
  ASSERT_THAT(ListDirectory(mnt_), IsOk());
  ASSERT_THAT(Unmount(), IsOk());
  {
    SCOPED_TRACE("before the change");
    ExpectNoDifference();
  }
  // An empty subvolume is removed as a directory (Linux 4.18 on).
  for (std::string_view name :
       {"becomes-dir", "made-again", "becomes-subvolume"}) {
    ASSERT_THAT(syscalls::rmdir(absl::StrCat(src_, "/", name)), IsOk());
  }
  ASSERT_THAT(Mkdir(src_ + "/becomes-dir"), IsOk());
  ASSERT_THAT(MakeSubvolume(src_, "made-again"), IsOk());
  ASSERT_THAT(MakeSubvolume(src_, "becomes-subvolume"), IsOk());
  ASSERT_THAT(MakeSubvolume(src_, "added"), IsOk());
  ASSERT_OK_AND_ASSIGN(Checked checked, Check(src_));
  EXPECT_THAT(
      checked.output,
      AllOf(HasSubstr("/becomes-dir: the cache has a subvolume there"),
            HasSubstr("/made-again: the cache has another subvolume there"),
            HasSubstr("/becomes-subvolume: the cache has an ordinary object"),
            HasSubstr("/added: the cache says that there is no such name"),
            Not(HasSubstr("/same"))));
}

// The next start looks up again what was changed before a crash.
TEST_F(FsckSourceTest, AChangedDirectoryWhereASubvolumeBegins) {
  ASSERT_OK_AND_ASSIGN(bool on_btrfs, IsOn(src_, BTRFS_SUPER_MAGIC));
  if (!on_btrfs) return;  // No other filesystem has any.
  ASSERT_THAT(Mkdir(src_ + "/changed"), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(Mount(), IsOk());
  ASSERT_THAT(syscalls::chmod(mnt_ + "/changed", 0700), IsOk());
  ASSERT_THAT(dcfs_->Crash(), IsOk());
  ASSERT_THAT(syscalls::rmdir(src_ + "/changed"), IsOk());
  ASSERT_THAT(MakeSubvolume(src_, "changed"), IsOk());
  ASSERT_OK_AND_ASSIGN(Checked checked, Check(src_));
  EXPECT_THAT(checked.output,
              AllOf(HasSubstr("compared "), Not(HasSubstr("/changed"))));
}

TEST_F(FsckSourceTest, WhatCannotBeComparedIsRefused) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(Mount(), IsOk());
  ASSERT_OK_AND_ASSIGN(Checked served, Check(src_));
  EXPECT_EQ(served.status, kOperationalError);
  EXPECT_THAT(served.output, HasSubstr("is in use by a running dcfs"));
  ASSERT_THAT(Unmount(), IsOk());

  ASSERT_OK_AND_ASSIGN(Checked other, Check(src_ + "/d"));
  EXPECT_EQ(other.status, kOperationalError);
  EXPECT_THAT(other.output,
              HasSubstr("was created for a different source directory"));

  ASSERT_OK_AND_ASSIGN(Checked repair, Check(src_, "", "-y"));
  EXPECT_EQ(repair.status, kUsageError);
  EXPECT_THAT(repair.output, HasSubstr("--with-source only reports"));

  ASSERT_THAT(RunSql("UPDATE cache_state SET schema_version = 20"), IsOk());
  ASSERT_OK_AND_ASSIGN(Checked older, Check(src_));
  EXPECT_EQ(older.status, kOperationalError);
  EXPECT_THAT(older.output, HasSubstr("mount it once first"));
}

}  // namespace
}  // namespace dcfs
