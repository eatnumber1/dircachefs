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
#include <sys/sysmacros.h>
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
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/ioctl_named_requests.h"  // IWYU pragma: keep
#include "dcfs/file_handle.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::Lt;
using ::testing::Not;
using ::testing::SizeIs;

// chosen: a target too long for an inode to hold on ext4 (60 bytes).
constexpr size_t kLongTarget = 200;
// chosen: more than a page.
constexpr size_t kManyBytes = 100000;

// fsck(8)'s exit statuses.
constexpr int kNoErrors = 0;
constexpr int kCorrected = 1;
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

// A writable snapshot `name` in `dir` of the subvolume at `source`.
absl::Status MakeSnapshot(std::string_view source, std::string_view dir,
                          std::string_view name) {
  btrfs_ioctl_vol_args_v2 args = {};
  name.copy(args.name, sizeof(args.name) - 1);
  ASSIGN_OR_RETURN(FileDescriptor from,
                   BackingOpenat(DirFd::kCwd, source, O_RDONLY | O_DIRECTORY));
  ASSIGN_OR_RETURN(FileDescriptor at,
                   BackingOpenat(DirFd::kCwd, dir, O_RDONLY | O_DIRECTORY));
  return BackingIoctl<BTRFS_IOC_SNAP_CREATE_V2>(at,
                                                {.args = args, .named = from})
      .status();
}

absl::StatusOr<absl::Time> AtimeOf(std::string_view path) {
  ASSIGN_OR_RETURN(struct stat st,
                   BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW));
  return absl::TimeFromTimespec(st.st_atim);
}

absl::StatusOr<FileHandle> HandleOf(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, path, O_PATH | O_NOFOLLOW));
  return FileHandle::FromFd(fd);
}

// stat(2) of `name` in the directory that `handle` opens on the mount `root`.
absl::StatusOr<struct stat> StatIn(std::string_view root,
                                   const FileHandle &handle,
                                   std::string_view name) {
  ASSIGN_OR_RETURN(FileDescriptor mount,
                   BackingOpenat(DirFd::kCwd, root, O_RDONLY | O_DIRECTORY));
  ASSIGN_OR_RETURN(FileDescriptor dir,
                   handle.OpenOn(mount, O_RDONLY | O_DIRECTORY));
  return BackingFstatat(dir, name, AT_SYMLINK_NOFOLLOW);
}

absl::Status OpenIn(std::string_view root, const FileHandle &handle) {
  ASSIGN_OR_RETURN(FileDescriptor mount,
                   BackingOpenat(DirFd::kCwd, root, O_RDONLY | O_DIRECTORY));
  return handle.OpenOn(mount, O_RDONLY).status();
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
    ASSIGN_OR_RETURN(dcfs_, StartDcfsMount({.source = src_,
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
        absl::StrCat("cache_db=", cache_, more_options),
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
  void ExpectOneDifference(std::string_view path, std::string_view how,
                           std::string_view more_options = "") const {
    ASSERT_OK_AND_ASSIGN(Checked checked, Check(src_, more_options));
    EXPECT_EQ(checked.status, kLeftUncorrected) << checked.output;
    EXPECT_THAT(checked.output,
                AllOf(HasSubstr(absl::StrCat(src_, "/", path, ": ", how)),
                      HasSubstr(" 1 difference,")));
  }

  absl::Status RunSql(std::string_view sql) const {
    sqlite3::ConnectionFactory factory = {.path = cache_, .vfs_name = ""};
    ASSIGN_OR_RETURN(sqlite3::Connection db, factory.Open());
    return db.ExecScript(sql);
  }

  // The one number that `sql` gives.
  absl::StatusOr<int64_t> NumberIn(std::string_view sql) const {
    sqlite3::ConnectionFactory factory = {.path = cache_, .vfs_name = ""};
    ASSIGN_OR_RETURN(sqlite3::Connection db, factory.Open());
    ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(sql));
    ASSIGN_OR_RETURN(bool found, stmt->Step());
    if (!found) return NotFoundErrorBuilder() << sql;
    int64_t number = stmt->Column<int64_t>(0);
    RETURN_IF_ERROR(stmt->Reset());
    return number;
  }

  // Repairs, and expects that all that was wrong could be: the check then finds
  // nothing more, before and after another mount.
  void ExpectRepaired(std::string_view more_options = "") {
    ASSERT_OK_AND_ASSIGN(Checked repaired, Check(src_, more_options, "-y"));
    EXPECT_EQ(repaired.status, kCorrected) << repaired.output;
    ExpectNoDifference(more_options);
  }

  std::string root_ = absl::StrCat(
      TestTmp(), "/",
      ::testing::UnitTest::GetInstance()->current_test_info()->name());
  std::string src_ = root_ + "/src";
  std::string mnt_ = root_ + "/mnt";
  std::string cache_ = root_ + "/cache.db";
  absl_nullable std::unique_ptr<DaemonMount> dcfs_;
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
  // XFS shows an ACL as trusted.SGI_ACL_FILE too.
  ASSERT_THAT(ChangeAcls(mnt_), IsOk());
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
  ASSERT_THAT(Mount(), IsOk());
  ASSERT_THAT(Snapshot(mnt_), IsOk());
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
  ASSERT_OK_AND_ASSIGN(Checked with_slash, Check(src_ + "/"));
  EXPECT_THAT(with_slash.output,
              AllOf(HasSubstr(src_ + "/fifo: "), HasSubstr(src_ + "/added: "),
                    Not(HasSubstr("//"))));
}

// The first request of a program that lists a directory has the attributes of
// some names with them, and the next only what the directory says of each: of a
// name that the cache knows no more of, it is that which the check compares.
// Which names a listing leaves so is proved
// (ListingPartTest.ANameMetHasTheRowThatTheReadingShows). No proof of the rest,
// and none tried: the kernel chooses the requests, and another program changes
// the source.
TEST_F(FsckSourceTest, NamesKnownFromAListingThatDiffer) {
  ASSERT_THAT(Mkdir(src_ + "/d"), IsOk());
  constexpr int kNames = 100;
  for (int i = 0; i < kNames; ++i) {
    ASSERT_THAT(WriteFile(absl::StrCat(src_, "/d/f", i), "f"), IsOk());
  }
  ASSERT_THAT(Mkdir(src_ + "/other"), IsOk());
  ASSERT_THAT(Mount(), IsOk());
  ASSERT_THAT(ListDirectory(mnt_ + "/d"), IsOkAndHolds(SizeIs(kNames)));
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_THAT(NumberIn("SELECT count(*) FROM dentries WHERE d_ino NOT NULL AND "
                       "name IN (CAST('f96' AS BLOB), CAST('f97' AS BLOB), "
                       "CAST('f98' AS BLOB))"),
              IsOkAndHolds(3));
  ExpectNoDifference();
  // (ext4 gives the new object the number of the one that is gone.)
  ASSERT_THAT(syscalls::unlink(src_ + "/d/f96"), IsOk());
  ASSERT_THAT(syscalls::symlink("f1", src_ + "/d/f96"), IsOk());
  ASSERT_THAT(syscalls::unlink(src_ + "/d/f97"), IsOk());
  ASSERT_THAT(syscalls::unlink(src_ + "/d/f98"), IsOk());
  ASSERT_THAT(syscalls::rename(src_ + "/other", src_ + "/d/f98"), IsOk());
  ASSERT_OK_AND_ASSIGN(Checked checked, Check(src_));
  EXPECT_EQ(checked.status, kLeftUncorrected) << checked.output;
  EXPECT_THAT(checked.output,
              AllOf(HasSubstr(src_ + "/d/f97: the cache has this name, and the "
                                     "source does not"),
                    HasSubstr(src_ + "/d/f96: the cache lists another object "
                                     "there"),
                    HasSubstr(src_ + "/d/f98: the cache lists another object "
                                     "there")));
  ExpectRepaired();
}

TEST_F(FsckSourceTest, AttributesThatDiffer) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(BackingTruncate(src_ + "/d/c", 1), IsOk());
  ExpectOneDifference("d/c", "the cache has size 4, not 1, mtime ");
}

// dcfs serves what its cache has, also where it is wrong, until the repair
// makes it unknown.
TEST_F(FsckSourceTest, ARepairHasDcfsServeTheSource) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(syscalls::unlink(src_ + "/fifo"), IsOk());
  ASSERT_THAT(WriteFile(src_ + "/added", "added"), IsOk());
  ASSERT_THAT(syscalls::rename(src_ + "/d/e/f", src_ + "/b"), IsOk());
  ASSERT_THAT(BackingTruncate(src_ + "/d/c", 1), IsOk());
  ASSERT_THAT(BackingRemovexattr(src_ + "/a", "user.old"), IsOk());
  ASSERT_THAT(SetXattr(src_ + "/a", "user.new", "x"), IsOk());
  ASSERT_THAT(SetXattr(src_ + "/d", "user.dir", "three"), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> there, Snapshot(src_));
  {
    SCOPED_TRACE("not repaired");
    ASSERT_OK_AND_ASSIGN(Checked checked, Check(src_));
    EXPECT_EQ(checked.status, kLeftUncorrected) << checked.output;
    EXPECT_THAT(checked.output, HasSubstr("with -y"));
    ASSERT_THAT(Mount(), IsOk());
    EXPECT_THAT(Snapshot(mnt_), IsOkAndHolds(Not(there)));
    ASSERT_THAT(Unmount(), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(int64_t rows, NumberIn("SELECT COUNT(*) FROM inodes"));
  ExpectRepaired();
  EXPECT_THAT(NumberIn("SELECT COUNT(*) FROM inodes"), IsOkAndHolds(rows));
  ASSERT_THAT(Mount(), IsOk());
  EXPECT_THAT(Snapshot(mnt_), IsOkAndHolds(there));
  ASSERT_THAT(Unmount(), IsOk());
  ExpectNoDifference();
}

// Only the cache has the time at which a directory was last listed through
// dcfs.
TEST_F(FsckSourceTest, ARepairKeepsAccessTimes) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  // Before the directory's last change, so that a listing moves it (relatime),
  // also one in the same tick of the kernel's clock.
  constexpr struct timespec kOld[2] = {{.tv_sec = 1, .tv_nsec = 0},
                                       {.tv_sec = 0, .tv_nsec = UTIME_OMIT}};
  ASSERT_THAT(BackingUtimensat(DirFd::kCwd, src_ + "/d", kOld, 0), IsOk());
  ASSERT_THAT(Mount(), IsOk());
  ASSERT_THAT(Snapshot(mnt_), IsOk());
  ASSERT_OK_AND_ASSIGN(absl::Time listed, AtimeOf(mnt_ + "/d"));
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_THAT(AtimeOf(src_ + "/d"), IsOkAndHolds(Lt(listed)));
  ASSERT_THAT(syscalls::chmod(src_ + "/d", 0700), IsOk());
  ExpectRepaired();
  ASSERT_THAT(Mount(), IsOk());
  EXPECT_THAT(AtimeOf(mnt_ + "/d"), IsOkAndHolds(listed));
  ASSERT_THAT(Unmount(), IsOk());
}

// A link made behind dcfs is one more than the cache counts. By its count the
// row, and with it the file's handle, would go with one of the names.
TEST_F(FsckSourceTest, ARepairDoesNotKeepALinkCountThatIsTooLow) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(Mount(), IsOk());
  ASSERT_THAT(Snapshot(mnt_), IsOk());
  ASSERT_OK_AND_ASSIGN(FileHandle handle, HandleOf(mnt_ + "/b"));
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_THAT(Link(src_ + "/b", src_ + "/b-again"), IsOk());
  ExpectRepaired();
  EXPECT_THAT(NumberIn("SELECT nlink IS NULL FROM inodes WHERE id = (SELECT "
                       "inode FROM dentries WHERE name = CAST('b' AS BLOB))"),
              IsOkAndHolds(1));
  ASSERT_THAT(Mount(), IsOk());
  ASSERT_THAT(syscalls::unlink(mnt_ + "/b"), IsOk());
  EXPECT_THAT(ReadFileToString(mnt_ + "/b-again"), IsOkAndHolds("/b"));
  EXPECT_THAT(OpenIn(mnt_, handle), IsOk());
  ASSERT_THAT(Unmount(), IsOk());
  ExpectNoDifference();
}

// The handles of NFS clients stay valid, of what is below a directory too that
// has no name in the cache any more.
TEST_F(FsckSourceTest, ARepairKeepsTheHandlesBelowAMovedDirectory) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(Mount(), IsOk());
  ASSERT_THAT(Snapshot(mnt_), IsOk());
  ASSERT_OK_AND_ASSIGN(FileHandle file, HandleOf(mnt_ + "/d/e/f"));
  ASSERT_OK_AND_ASSIGN(FileHandle dir, HandleOf(mnt_ + "/d/e"));
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_THAT(syscalls::rename(src_ + "/d/e", src_ + "/moved"), IsOk());
  ExpectRepaired();
  ASSERT_THAT(Mount(), IsOk());
  EXPECT_THAT(OpenIn(mnt_, file), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat above, StatIn(mnt_, dir, ".."));
  ASSERT_OK_AND_ASSIGN(struct stat root, BackingFstatat(DirFd::kCwd, mnt_));
  EXPECT_EQ(above.st_ino, root.st_ino);
  ASSERT_THAT(Unmount(), IsOk());
  ExpectNoDifference();
}

// The row of what was moved below a mountpoint name behind dcfs still says that
// it is outside, and so do the rows below it, where nothing differs.
TEST_F(FsckSourceTest, WhatWasMovedBelowAMountpointIsNotKnownToBeOutside) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(Mkdir(src_ + "/o"), IsOk());
  ASSERT_THAT(WriteFile(src_ + "/o/f", "file"), IsOk());
  ASSERT_THAT(Mount({"mountpoints=d"}), IsOk());
  ASSERT_THAT(Snapshot(mnt_), IsOk());
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_OK_AND_ASSIGN(int64_t file,
                       NumberIn("SELECT inode FROM dentries WHERE parent != 1 "
                                "AND name = CAST('f' AS BLOB)"));
  ASSERT_OK_AND_ASSIGN(int64_t dir,
                       NumberIn("SELECT inode FROM dentries WHERE parent = 1 "
                                "AND name = CAST('o' AS BLOB)"));
  std::string outside = absl::StrCat(
      "SELECT COUNT(*) FROM inodes WHERE nlink IS NOT NULL AND id IN (", dir,
      ", ", file, ")");
  ASSERT_THAT(NumberIn(outside), IsOkAndHolds(2));
  ASSERT_THAT(syscalls::rename(src_ + "/o", src_ + "/d/o"), IsOk());
  ExpectRepaired(",mountpoints=d");
  EXPECT_THAT(NumberIn(outside), IsOkAndHolds(0));
}

// After a crash too the next start keeps what the last stop left dirty and the
// crashed run did not touch, so a difference there is one.
TEST_F(FsckSourceTest, WhatTheCrashedRunCarriedIsCompared) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(Mount(), IsOk());
  ASSERT_THAT(syscalls::chmod(mnt_ + "/b", 0600), IsOk());
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_THAT(Mount(), IsOk());
  ASSERT_THAT(dcfs_->Crash(), IsOk());
  ExpectNoDifference();
  ASSERT_THAT(syscalls::chmod(src_ + "/b", 0640), IsOk());
  ExpectOneDifference("b", "the cache has mode 0100600, not 0100640");
  ExpectRepaired();
  // Another boot's start carries nothing.
  ASSERT_THAT(syscalls::chmod(src_ + "/b", 0644), IsOk());
  ASSERT_THAT(RunSql("UPDATE cache_state SET boot_id = 'another'"), IsOk());
  ExpectNoDifference();
}

TEST_F(FsckSourceTest, ACacheThatCannotBeWrittenIsNotRepaired) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(syscalls::chmod(src_ + "/b", 0640), IsOk());
  ASSERT_THAT(RunSql("CREATE TRIGGER refuse BEFORE UPDATE ON inodes "
                     "BEGIN SELECT RAISE(ABORT, 'refused'); END"),
              IsOk());
  ASSERT_OK_AND_ASSIGN(Checked checked, Check(src_, "", "-y"));
  EXPECT_EQ(checked.status, kOperationalError | kLeftUncorrected);
  EXPECT_THAT(checked.output,
              AllOf(HasSubstr("nothing was repaired: "), HasSubstr("refused")));
  ASSERT_THAT(RunSql("DROP TRIGGER refuse"), IsOk());
  ExpectRepaired();
}

// Where most is wrong, the check notes no more of it, and says what is cheaper.
TEST_F(FsckSourceTest, ACacheThatIsWrongAboutMostIsNotRepaired) {
  constexpr int kFiles = 1002;  // Two more than is always repaired.
  for (int i = 0; i < kFiles; ++i) {
    ASSERT_THAT(WriteFile(absl::StrCat(src_, "/", i), ""), IsOk());
  }
  ASSERT_THAT(WriteFile(src_ + "/gone", ""), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  for (int i = 0; i < kFiles; ++i) {
    ASSERT_THAT(syscalls::chmod(absl::StrCat(src_, "/", i), 0600), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(Checked checked, Check(src_));
  EXPECT_THAT(
      checked.output,
      AllOf(HasSubstr("-y repairs nothing here, as too much differs"),
            HasSubstr("delete the database"), Not(HasSubstr("with -y"))));
  ASSERT_OK_AND_ASSIGN(Checked repaired, Check(src_, "", "-y"));
  EXPECT_EQ(repaired.status, kLeftUncorrected);
  EXPECT_THAT(repaired.output,
              AllOf(HasSubstr(" 1002 differences"),
                    HasSubstr("-y repairs nothing here, as too much differs"),
                    HasSubstr("delete the database")));
  // As a crash in the middle of a removal leaves it.
  ASSERT_THAT(syscalls::unlink(src_ + "/gone"), IsOk());
  ASSERT_THAT(RunSql("DELETE FROM dentries WHERE name = CAST('gone' AS BLOB)"),
              IsOk());
  ASSERT_THAT(RunSql("UPDATE inodes SET attrs_valid = 0 WHERE id = 1"), IsOk());
  ASSERT_OK_AND_ASSIGN(checked, Check(src_, "", "-y"));
  EXPECT_THAT(checked.output,
              HasSubstr("kept 1 row whose object has no name: too much "
                        "differs for a repair"));
  // As many as always are.
  for (std::string name : {"0", "1"}) {
    ASSERT_THAT(syscalls::chmod(absl::StrCat(src_, "/", name), 0644), IsOk());
    ASSERT_THAT(RunSql(absl::StrCat(
                    "UPDATE inodes SET attrs_valid = 0 WHERE id = (SELECT "
                    "inode FROM dentries WHERE name = CAST('",
                    name, "' AS BLOB))")),
                IsOk());
  }
  ExpectRepaired();
  {
    SCOPED_TRACE("rows that cannot be decoded");
    ASSERT_THAT(RunSql("UPDATE inodes SET uid = -1"), IsOk());
    ASSERT_OK_AND_ASSIGN(checked, Check(src_, "", "-y"));
    EXPECT_EQ(checked.status, kLeftUncorrected);
    EXPECT_THAT(checked.output,
                HasSubstr("-y repairs nothing here, as too much differs"));
  }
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
  // Nor can the check make it unknown. The rest it does.
  ASSERT_THAT(syscalls::chmod(src_ + "/b", 0640), IsOk());
  ASSERT_OK_AND_ASSIGN(Checked advised, Check(src_));
  EXPECT_EQ(advised.status, kLeftUncorrected);
  EXPECT_THAT(advised.output, AllOf(HasSubstr("repairs 1 of the 2. "),
                                    HasSubstr("delete the database")));
  ASSERT_OK_AND_ASSIGN(Checked repaired, Check(src_, "", "-y"));
  EXPECT_EQ(repaired.status, kCorrected | kLeftUncorrected) << repaired.output;
  EXPECT_THAT(repaired.output, HasSubstr("delete the database"));
  ExpectOneDifference("short", "the cache has the target wrong, not a");
  // One that the cache does not have is no difference.
  ASSERT_THAT(RunSql("DELETE FROM symlinks"), IsOk());
  ExpectNoDifference();
}

TEST_F(FsckSourceTest, WhatTheCacheDoesNotKnowIsNoDifference) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_OK_AND_ASSIGN(bool on_btrfs, IsOn(src_, BTRFS_SUPER_MAGIC));
  if (on_btrfs) ASSERT_THAT(MakeSubvolume(src_, "subvolume"), IsOk());
  ASSERT_THAT(Mount(), IsOk());
  ASSERT_THAT(Unmount(), IsOk());
  ExpectNoDifference();
  // Only the times: the cache has the rest of the file's attributes.
  if (on_btrfs) return;  // Whose subvolumes CacheAll cannot list.
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(RunSql("UPDATE inodes SET atime_s = NULL, atime_ns = NULL, "
                     "mtime_s = NULL, mtime_ns = NULL, ctime_s = NULL, "
                     "ctime_ns = NULL"),
              IsOk());
  ExpectNoDifference();
}

// The dirty rows of another boot, or of another mount of the source, are read
// again by the next start, those of a clean stop too.
TEST_F(FsckSourceTest, ADirtyRowOfAnotherMountIsLeftToTheStart) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(Mount(), IsOk());
  ASSERT_THAT(syscalls::chmod(mnt_ + "/b", 0600), IsOk());
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_THAT(syscalls::chmod(src_ + "/b", 0640), IsOk());
  ExpectOneDifference("b", "the cache has mode 0100600, not 0100640");
  for (std::string_view other :
       {"UPDATE cache_state SET mount_id = mount_id + 1",
        "UPDATE cache_state SET boot_id = 'another'"}) {
    SCOPED_TRACE(other);
    ASSERT_THAT(RunSql(other), IsOk());
    ExpectNoDifference();
  }
}

// The next start looks up again the name of what was changed before a crash.
TEST_F(FsckSourceTest, AnotherObjectInTheChangedOnesPlaceIsNoDifference) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(Mount(), IsOk());
  ASSERT_THAT(syscalls::chmod(mnt_ + "/b", 0600), IsOk());
  ASSERT_THAT(dcfs_->Crash(), IsOk());
  ASSERT_THAT(WriteFile(src_ + "/new", "new"), IsOk());
  ASSERT_THAT(syscalls::rename(src_ + "/new", src_ + "/b"), IsOk());
  ASSERT_OK_AND_ASSIGN(Checked checked, Check(src_));
  EXPECT_THAT(checked.output,
              AllOf(HasSubstr("compared "), Not(HasSubstr("/b: "))));
}

// Any id that SQLite takes is a row's: a wrong one too ends in a verdict.
TEST_F(FsckSourceTest, ARowWhoseIdIsFarFromTheOthers) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  std::string id =
      "(SELECT inode FROM dentries WHERE name = CAST('fifo' AS BLOB))";
  for (std::string_view far : {"4611686018427387904", "-4611686018427387904"}) {
    SCOPED_TRACE(far);
    ASSERT_THAT(
        RunSql(absl::StrCat(
            "PRAGMA foreign_keys = OFF; BEGIN; UPDATE xattrs SET inode = ", far,
            " WHERE inode = ", id, "; UPDATE inodes SET id = ", far,
            " WHERE id = ", id, "; UPDATE dentries SET inode = ", far,
            " WHERE name = CAST('fifo' AS BLOB); COMMIT")),
        IsOk());
    ExpectNoDifference();
  }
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

// Where only a value cannot be decoded, the row forgets its attributes and
// stays, for the file handles of NFS clients.
TEST_F(FsckSourceTest, AValueThatCannotBeDecodedIsForgotten) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(Mount(), IsOk());
  ASSERT_THAT(Snapshot(mnt_), IsOk());
  ASSERT_OK_AND_ASSIGN(FileHandle file, HandleOf(mnt_ + "/b"));
  ASSERT_OK_AND_ASSIGN(FileHandle dir, HandleOf(mnt_ + "/d"));
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_THAT(RunSql("UPDATE inodes SET mtime_ns = 1000000000 WHERE id IN "
                     "(SELECT inode FROM dentries WHERE name IN "
                     "(CAST('b' AS BLOB), CAST('d' AS BLOB)))"),
              IsOk());
  ASSERT_THAT(RunSql("UPDATE inodes SET uid = -1 WHERE id = (SELECT inode "
                     "FROM dentries WHERE name = CAST('fifo' AS BLOB))"),
              IsOk());
  ASSERT_OK_AND_ASSIGN(Checked checked, Check(src_));
  EXPECT_THAT(checked.output, HasSubstr("with -y in place of -n repairs the "
                                        "cache"));
  ASSERT_OK_AND_ASSIGN(Checked repaired, Check(src_, "", "-y"));
  EXPECT_EQ(repaired.status, kCorrected) << repaired.output;
  EXPECT_THAT(repaired.output, HasSubstr(" cannot be decoded: "));
  ExpectNoDifference();
  ASSERT_THAT(Mount(), IsOk());
  EXPECT_THAT(OpenIn(mnt_, file), IsOk());
  EXPECT_THAT(OpenIn(mnt_, dir), IsOk());
  EXPECT_THAT(ReadFileToString(mnt_ + "/b"), IsOkAndHolds("/b"));
  EXPECT_THAT(ReadFileToString(mnt_ + "/d/c"), IsOkAndHolds("/d/c"));
  ASSERT_THAT(Unmount(), IsOk());
  ExpectNoDifference();
}

// The root's row is never deleted. A bad attribute of it is forgotten; without
// its generation or its handle the cache is not known to be the source's, so
// that neither the check nor a start takes it.
TEST_F(FsckSourceTest, ADamagedRootRowIsNotDeleted) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(BackingTruncate(src_ + "/b", 1), IsOk());
  for (std::string_view damage :
       {"fuse_gen = -1", "handle_type = 1099511627776", "handle = NULL"}) {
    SCOPED_TRACE(damage);
    ASSERT_OK_AND_ASSIGN(std::string before, ReadFileToString(cache_));
    ASSERT_THAT(
        RunSql(absl::StrCat("UPDATE inodes SET ", damage, " WHERE id = 1")),
        IsOk());
    ASSERT_OK_AND_ASSIGN(Checked checked, Check(src_, "", "-y"));
    EXPECT_THAT(checked.output,
                HasSubstr("the cache was not compared with the source: "));
    EXPECT_THAT(NumberIn("SELECT COUNT(*) FROM inodes WHERE id = 1"),
                IsOkAndHolds(1));
    EXPECT_THAT(Mount(), Not(IsOk()));
    ASSERT_THAT(WriteFile(cache_, before), IsOk());
  }
  // The damage is said too where there is no source to compare with.
  ASSERT_THAT(RunSql("UPDATE inodes SET fuse_gen = -1 WHERE id = 1"), IsOk());
  ASSERT_OK_AND_ASSIGN(Checked checked, Check(root_ + "/none", "", "-y"));
  EXPECT_THAT(checked.output, AllOf(HasSubstr("fuse_gen: -1 is out of range"),
                                    Not(HasSubstr(": clean"))));
  ASSERT_THAT(RunSql("UPDATE inodes SET fuse_gen = 0 WHERE id = 1"), IsOk());
  ASSERT_THAT(RunSql("UPDATE inodes SET uid = -1 WHERE id = 1"), IsOk());
  ExpectRepaired();
}

// Without its generation or its handle a row serves no file handle, and goes.
// Its object gets another.
TEST_F(FsckSourceTest, ARowWhoseIdentityCannotBeDecodedIsDeleted) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(RunSql("UPDATE inodes SET fuse_gen = -1 WHERE id = (SELECT "
                     "inode FROM dentries WHERE name = CAST('b' AS BLOB))"),
              IsOk());
  ASSERT_THAT(RunSql("UPDATE inodes SET handle_type = 1099511627776 WHERE id = "
                     "(SELECT inode FROM dentries WHERE name = CAST('d' AS "
                     "BLOB))"),
              IsOk());
  ASSERT_OK_AND_ASSIGN(int64_t rows, NumberIn("SELECT COUNT(*) FROM inodes"));
  ExpectRepaired();
  EXPECT_THAT(NumberIn("SELECT COUNT(*) FROM inodes"), IsOkAndHolds(rows - 2));
  ASSERT_THAT(Mount(), IsOk());
  EXPECT_THAT(ReadFileToString(mnt_ + "/b"), IsOkAndHolds("/b"));
  EXPECT_THAT(ReadFileToString(mnt_ + "/d/c"), IsOkAndHolds("/d/c"));
  ASSERT_THAT(Unmount(), IsOk());
  ExpectNoDifference();
}

// What another mount covers is not cached, and changes as it likes. What is
// outside is compared as ever.
TEST_F(FsckSourceTest, BelowAMountpointNothingIsCompared) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(Mount({"mountpoints=d"}), IsOk());
  ASSERT_THAT(Snapshot(mnt_), IsOk());
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_THAT(WriteFile(src_ + "/d/added", "added"), IsOk());
  ASSERT_THAT(syscalls::unlink(src_ + "/d/c"), IsOk());
  // An object with a name on each side: dcfs caches nothing of it.
  ASSERT_THAT(syscalls::chmod(src_ + "/d/a-again", 0600), IsOk());
  ExpectNoDifference(",mountpoints=d");
  {
    SCOPED_TRACE("the name taken out");
    ExpectNoDifference();
  }
  ASSERT_THAT(BackingTruncate(src_ + "/b", 1), IsOk());
  ExpectOneDifference("b", "the cache has size 2, not 1, mtime ",
                      ",mountpoints=d");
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
  ExpectNoDifference(",mountpoints=d");
}

// A start that recovers goes by no name of what a mutation left dirty: a power
// loss may have undone the move that took it outside. So it forgets what is in
// such a directory.
TEST_F(FsckSourceTest, InAChangedDirectoryNothingIsComparedAfterACrash) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(Mkdir(src_ + "/o"), IsOk());
  ASSERT_THAT(WriteFile(src_ + "/o/f", "file"), IsOk());
  // Without the name first, so that the file has no mutation's dirty row.
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(Mount({"mountpoints=d"}), IsOk());
  ASSERT_THAT(syscalls::chmod(mnt_ + "/o", 0700), IsOk());
  ASSERT_THAT(dcfs_->Crash(), IsOk());
  ASSERT_THAT(SetXattr(src_ + "/o/f", "user.new", "x"), IsOk());
  ExpectNoDifference(",mountpoints=d");
}

// A start with a name that the last one had not forgets what the cached names
// do not show to be outside: no difference, though the cache has it still.
TEST_F(FsckSourceTest, WhatANewMountpointHasTheStartForgetIsNotCompared) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(WriteFile(src_ + "/d/e/added", "added"), IsOk());
  ASSERT_THAT(BackingTruncate(src_ + "/d/c", 1), IsOk());
  // Its other name is outside.
  ASSERT_THAT(SetXattr(src_ + "/d/a-again", "user.new", "x"), IsOk());
  {
    SCOPED_TRACE("without the name");
    ASSERT_OK_AND_ASSIGN(Checked checked, Check(src_));
    EXPECT_THAT(checked.output,
                AllOf(HasSubstr("/d/e/added: "), HasSubstr("/d/c: "),
                      HasSubstr("there is no xattr user.new")));
  }
  ExpectNoDifference(",mountpoints=d");
  ASSERT_THAT(BackingTruncate(src_ + "/b", 1), IsOk());
  ExpectOneDifference("b", "the cache has size 2, not 1, mtime ",
                      ",mountpoints=d");
}

// Nor is the link count of such an object, which that start forgets too.
TEST_F(FsckSourceTest, ALinkCountThatANewMountpointHasForgottenIsNotCompared) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(BackingLinkat(DirFd::kCwd, src_ + "/d/c", DirFd::kCwd,
                            src_ + "/d/linked", 0),
              IsOk());
  ExpectNoDifference(",mountpoints=d");
  ASSERT_OK_AND_ASSIGN(Checked checked, Check(src_));
  EXPECT_THAT(checked.output, HasSubstr("/d/c: the cache has link count 1, "
                                        "not 2"));
}

// The cache has a mountpoint made since as absent: the start with its name
// makes that unknown.
TEST_F(FsckSourceTest, AMountpointMadeSinceIsNoDifference) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(Mkdir(src_ + "/made"), IsOk());
  // The root's own attributes are one.
  ASSERT_OK_AND_ASSIGN(Checked checked, Check(src_, ",mountpoints=made"));
  EXPECT_THAT(checked.output,
              AllOf(HasSubstr(" 1 difference,"), Not(HasSubstr("/made"))));
  ASSERT_OK_AND_ASSIGN(Checked without, Check(src_));
  EXPECT_THAT(without.output,
              HasSubstr("/made: the cache says that there is no such name"));
}

// A directory below a mountpoint name is reached by a handle. dcfs records the
// subvolume it finds there, and asks for the name again each time.
TEST_F(FsckSourceTest, ASubvolumeBelowAMountpointIsNotCompared) {
  ASSERT_OK_AND_ASSIGN(bool on_btrfs, IsOn(src_, BTRFS_SUPER_MAGIC));
  if (!on_btrfs) return;  // No other filesystem has any.
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(MakeSubvolume(src_ + "/d/e", "sub"), IsOk());
  ASSERT_THAT(Mount(), IsOk());
  ASSERT_OK_AND_ASSIGN(FileHandle handle, HandleOf(mnt_ + "/d/e"));
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_THAT(Mount({"mountpoints=d"}), IsOk());
  ASSERT_THAT(StatIn(mnt_, handle, "sub"), IsOk());
  ASSERT_THAT(Unmount(), IsOk());
  ExpectNoDifference(",mountpoints=d");
  ASSERT_THAT(syscalls::rmdir(src_ + "/d/e/sub"), IsOk());
  ASSERT_THAT(Mkdir(src_ + "/d/e/sub"), IsOk());
  ExpectNoDifference(",mountpoints=d");
}

// A start with a new name that is a subvolume's forgets nothing: an object with
// a name that the cache does not know has none in there.
TEST_F(FsckSourceTest, AMountpointThatIsASubvolumeHasTheStartForgetNothing) {
  ASSERT_OK_AND_ASSIGN(bool on_btrfs, IsOn(src_, BTRFS_SUPER_MAGIC));
  if (!on_btrfs) return;  // No other filesystem has any.
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(MakeSubvolume(src_, "sub"), IsOk());
  ASSERT_THAT(Mount(), IsOk());
  // Its other name is in d.
  ASSERT_THAT(syscalls::stat(mnt_ + "/a"), IsOk());
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_THAT(BackingTruncate(src_ + "/a", 1), IsOk());
  ExpectOneDifference("a", "the cache has size 2, not 1, mtime ",
                      ",mountpoints=sub");
  ExpectNoDifference(",mountpoints=d");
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
  ExpectRepaired();
}

TEST_F(FsckSourceTest, ASubvolumesRowThatCannotBeDecodedIsDeleted) {
  ASSERT_OK_AND_ASSIGN(bool on_btrfs, IsOn(src_, BTRFS_SUPER_MAGIC));
  if (!on_btrfs) return;  // No other filesystem has any.
  ASSERT_THAT(MakeSubvolume(src_, "subvolume"), IsOk());
  ASSERT_THAT(Mount(), IsOk());
  ASSERT_THAT(ListDirectory(mnt_), IsOk());
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_THAT(RunSql("UPDATE subvolumes SET mtime_ns = 1000000000"), IsOk());
  ExpectOneDifference("subvolume", "the cache has what dcfs never writes: ");
  ExpectRepaired();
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

// A snapshot has an empty directory where a subvolume was in what it was taken
// of, with no identity of its own.
TEST_F(FsckSourceTest, ThePlaceOfASubvolumeInASnapshot) {
  ASSERT_OK_AND_ASSIGN(bool on_btrfs, IsOn(src_, BTRFS_SUPER_MAGIC));
  if (!on_btrfs) return;  // No other filesystem has any.
  ASSERT_THAT(MakeSubvolume(src_, "taken"), IsOk());
  for (std::string_view name : {"place", "replaced"}) {
    ASSERT_THAT(MakeSubvolume(src_ + "/taken", name), IsOk());
  }
  ASSERT_THAT(MakeSnapshot(src_ + "/taken", src_, "snapshot"), IsOk());
  src_ += "/snapshot";
  ASSERT_THAT(Mount(), IsOk());
  ASSERT_THAT(ListDirectory(mnt_), IsOk());
  ASSERT_THAT(Unmount(), IsOk());
  ExpectNoDifference();
  ASSERT_THAT(syscalls::rmdir(src_ + "/replaced"), IsOk());
  ASSERT_THAT(MakeSubvolume(src_, "replaced"), IsOk());
  ASSERT_OK_AND_ASSIGN(Checked checked, Check(src_));
  EXPECT_THAT(
      checked.output,
      AllOf(HasSubstr("/replaced: the cache has another subvolume there"),
            Not(HasSubstr("/place"))));
}

// A program may change the source through a mount that outlived its dcfs.
TEST_F(FsckSourceTest, ACacheWithALiveMountIsRefused) {
  ASSERT_THAT(MakeTree(src_), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  // Another mount that lives stands for one of this cache.
  std::string first = cache_;
  cache_ += ".other";
  ASSERT_THAT(Mount(), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstatat(DirFd::kCwd, mnt_));
  cache_ = first;
  ASSERT_THAT(RunSql(absl::StrCat("INSERT INTO held_mounts VALUES (",
                                  minor(st.st_dev), ")")),
              IsOk());
  ASSERT_OK_AND_ASSIGN(Checked checked, Check(src_));
  EXPECT_EQ(checked.status, kOperationalError);
  EXPECT_THAT(checked.output,
              HasSubstr("may still write through an earlier dcfs mount"));
  ASSERT_THAT(Unmount(), IsOk());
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

  ASSERT_OK_AND_ASSIGN(Checked boot, Check(src_, "", "-a"));
  EXPECT_EQ(boot.status, kUsageError);

  // As 0.3.0 left it, whose record names no mountpoint.
  ASSERT_THAT(RunSql("UPDATE cache_state SET closed_mountpoints = ''"), IsOk());
  ASSERT_OK_AND_ASSIGN(Checked earlier, Check(src_));
  EXPECT_EQ(earlier.status, kOperationalError);
  EXPECT_THAT(earlier.output, HasSubstr("the cache is of an earlier dcfs"));

  ASSERT_THAT(RunSql("UPDATE cache_state SET schema_version = 20"), IsOk());
  ASSERT_OK_AND_ASSIGN(Checked older, Check(src_));
  EXPECT_EQ(older.status, kOperationalError);
  EXPECT_THAT(older.output, HasSubstr("mount it once first"));
}

// SOURCE is a whole filesystem, or a directory of one.
class WholeSourceTest : public FsckSourceTest {
 protected:
  void SetUp() override {
    FsckSourceTest::SetUp();
    ASSERT_THAT(Mkdir(disk_), IsOk());
    // Both disks have the same.
    ASSERT_OK_AND_ASSIGN(bool xfs, IsOn(root_, XFS_SUPER_MAGIC));
    ASSERT_OK_AND_ASSIGN(bool btrfs, IsOn(root_, BTRFS_SUPER_MAGIC));
    std::string type = "ext4";
    if (xfs) type = "xfs";
    if (btrfs) type = "btrfs";
    ASSERT_THAT(BackingMount("/dev/vdc", disk_, type.c_str(), 0, nullptr),
                IsOk());
    ASSERT_THAT(Mkdir(dir_), IsOk());
  }
  void TearDown() override {
    if (bound_) EXPECT_THAT(BackingUmount2(src_, 0), IsOk());
    EXPECT_THAT(BackingUmount2(disk_, 0), IsOk());
  }

  // Has `dir` be SOURCE.
  absl::Status Bind(const std::string &dir) {
    RETURN_IF_ERROR(BackingMount(dir.c_str(), src_, nullptr, MS_BIND, nullptr));
    bound_ = true;
    return absl::OkStatus();
  }

  // Has the cache lose the name `name` of a file, as a start does after a crash
  // that cut its removal short.
  absl::Status LoseName(std::string_view name) const {
    return RunSql(absl::StrCat("DELETE FROM dentries WHERE name = CAST('", name,
                               "' AS BLOB)"));
  }
  absl::StatusOr<int64_t> Rows() const {
    return NumberIn("SELECT COUNT(*) FROM inodes");
  }

  std::string disk_ = root_ + "/disk";
  std::string dir_ = absl::StrCat(
      disk_, "/",
      ::testing::UnitTest::GetInstance()->current_test_info()->name());
  bool bound_ = false;
};

// A crash in the middle of a removal leaves the row of an object that is gone.
// Only the check can tell, and only where nothing else can name the object.
TEST_F(WholeSourceTest, TheRowOfWhatIsGoneIsDeleted) {
  ASSERT_THAT(Bind(disk_), IsOk());
  ASSERT_THAT(WriteFile(dir_ + "/stays", "stays"), IsOk());
  ASSERT_THAT(WriteFile(dir_ + "/gone", "gone"), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_OK_AND_ASSIGN(int64_t rows, Rows());
  ASSERT_THAT(syscalls::unlink(dir_ + "/gone"), IsOk());
  ASSERT_THAT(LoseName("gone"), IsOk());
  // (The directory's times differ, as its change was behind dcfs.)
  ASSERT_OK_AND_ASSIGN(Checked checked, Check(src_));
  EXPECT_THAT(checked.output,
              HasSubstr("kept 1 row whose object has no name: 1 of them can "
                        "go, their objects being gone: -y deletes them"));
  EXPECT_THAT(Rows(), IsOkAndHolds(rows));
  ASSERT_OK_AND_ASSIGN(Checked repaired, Check(src_, "", "-y"));
  EXPECT_EQ(repaired.status, kCorrected) << repaired.output;
  EXPECT_THAT(repaired.output,
              AllOf(HasSubstr("deleted 1 row, whose object is gone"),
                    Not(HasSubstr("kept "))));
  EXPECT_THAT(Rows(), IsOkAndHolds(rows - 1));
  ExpectNoDifference();
}

// Both names of a difference and the row go, and what was in a directory that
// is gone keeps its handle where it is now.
TEST_F(WholeSourceTest, WhatIsInADirectoryThatIsGoneKeepsItsHandle) {
  ASSERT_THAT(Bind(disk_), IsOk());
  ASSERT_THAT(Mkdir(dir_ + "/d"), IsOk());
  ASSERT_THAT(WriteFile(dir_ + "/d/f", "f"), IsOk());
  ASSERT_THAT(Mount(), IsOk());
  ASSERT_THAT(Snapshot(mnt_), IsOk());
  std::string below = dir_.substr(disk_.size());
  ASSERT_OK_AND_ASSIGN(FileHandle handle,
                       HandleOf(absl::StrCat(mnt_, below, "/d/f")));
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_OK_AND_ASSIGN(int64_t rows, Rows());
  ASSERT_THAT(syscalls::rename(dir_ + "/d/f", dir_ + "/f"), IsOk());
  ASSERT_THAT(syscalls::rmdir(dir_ + "/d"), IsOk());
  ExpectRepaired();
  EXPECT_THAT(Rows(), IsOkAndHolds(rows - 1));
  ASSERT_THAT(Mount(), IsOk());
  EXPECT_THAT(OpenIn(mnt_, handle), IsOk());
  ASSERT_THAT(Unmount(), IsOk());
}

// Another program may hold what has no name any more.
TEST_F(WholeSourceTest, WhatIsHeldOpenKeepsItsRow) {
  ASSERT_THAT(Bind(disk_), IsOk());
  ASSERT_THAT(WriteFile(dir_ + "/held", "held"), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_OK_AND_ASSIGN(int64_t rows, Rows());
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                         BackingOpenat(DirFd::kCwd, dir_ + "/held", O_RDONLY));
    ASSERT_THAT(syscalls::unlink(dir_ + "/held"), IsOk());
    ASSERT_OK_AND_ASSIGN(Checked repaired, Check(src_, "", "-y"));
    EXPECT_EQ(repaired.status, kCorrected) << repaired.output;
    EXPECT_THAT(repaired.output,
                HasSubstr("kept 1 row whose object has no name: their objects "
                          "may still be there"));
    EXPECT_THAT(Rows(), IsOkAndHolds(rows));
  }
  ASSERT_OK_AND_ASSIGN(Checked repaired, Check(src_, "", "-y"));
  EXPECT_EQ(repaired.status, kNoErrors) << repaired.output;
  EXPECT_THAT(Rows(), IsOkAndHolds(rows - 1));
}

// A file may have a link outside the directory, and nothing shows whether it
// does: its recorded link count can say 1 for that one alone.
TEST_F(WholeSourceTest, ABindMountOfADirectoryKeepsItsRows) {
  ASSERT_THAT(Bind(dir_), IsOk());
  ASSERT_THAT(WriteFile(dir_ + "/linked", "linked"), IsOk());
  ASSERT_THAT(Link(dir_ + "/linked", disk_ + "/outside"), IsOk());
  ASSERT_THAT(WriteFile(dir_ + "/gone", "gone"), IsOk());
  ASSERT_THAT(Mount(), IsOk());
  ASSERT_THAT(Snapshot(mnt_), IsOk());
  ASSERT_OK_AND_ASSIGN(FileHandle handle, HandleOf(mnt_ + "/linked"));
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_OK_AND_ASSIGN(int64_t rows, Rows());
  for (std::string_view name : {"/linked", "/gone"}) {
    ASSERT_THAT(syscalls::unlink(absl::StrCat(dir_, name)), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(Checked repaired, Check(src_, "", "-y"));
  EXPECT_EQ(repaired.status, kCorrected) << repaired.output;
  EXPECT_THAT(repaired.output,
              HasSubstr("kept 2 rows whose object has no name: the source is "
                        "only a directory in its filesystem"));
  EXPECT_THAT(Rows(), IsOkAndHolds(rows));
  ASSERT_THAT(Mount(), IsOk());
  EXPECT_THAT(OpenIn(mnt_, handle), IsOk());
  ASSERT_THAT(Unmount(), IsOk());
}

// What a read-only filesystem says is gone may be back after a power loss: a
// disk error makes one read-only with its last changes in memory alone.
TEST_F(WholeSourceTest, AReadOnlySourceKeepsItsRows) {
  ASSERT_THAT(Bind(disk_), IsOk());
  ASSERT_THAT(WriteFile(dir_ + "/gone", "gone"), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_OK_AND_ASSIGN(int64_t rows, Rows());
  ASSERT_THAT(syscalls::unlink(dir_ + "/gone"), IsOk());
  ASSERT_THAT(BackingMount(nullptr, src_, nullptr,
                           MS_REMOUNT | MS_BIND | MS_RDONLY, nullptr),
              IsOk());
  ASSERT_OK_AND_ASSIGN(Checked repaired, Check(src_, "", "-y"));
  EXPECT_THAT(repaired.output, HasSubstr("the source is read-only"));
  EXPECT_THAT(Rows(), IsOkAndHolds(rows));
}

// So does one of which the cache holds what dcfs never writes: the walk passed
// over it.
TEST_F(WholeSourceTest, ANamelessRowWhoseHandleCannotBeDecodedIsDeleted) {
  for (std::string_view name : {"/gone", "/lost", "/lost-too"}) {
    ASSERT_THAT(WriteFile(absl::StrCat(dir_, name), name), IsOk());
  }
  ASSERT_THAT(Bind(disk_), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  auto row_of = [](std::string_view name) {
    return absl::StrCat("(SELECT inode FROM dentries WHERE name = CAST('", name,
                        "' AS BLOB))");
  };
  ASSERT_THAT(RunSql(absl::StrCat(
                  "UPDATE inodes SET handle_type = 1099511627776 WHERE id = ",
                  row_of("lost"))),
              IsOk());
  ASSERT_THAT(
      RunSql(absl::StrCat("UPDATE inodes SET handle_type = NULL, handle = NULL "
                          "WHERE id = ",
                          row_of("lost-too"))),
      IsOk());
  for (std::string name : {"gone", "lost", "lost-too"}) {
    ASSERT_THAT(syscalls::unlink(absl::StrCat(dir_, "/", name)), IsOk());
    ASSERT_THAT(LoseName(name), IsOk());
  }
  ASSERT_THAT(RunSql("UPDATE inodes SET attrs_valid = 0"), IsOk());
  ASSERT_OK_AND_ASSIGN(int64_t rows, Rows());
  ASSERT_OK_AND_ASSIGN(Checked checked, Check(src_));
  EXPECT_EQ(checked.status, kLeftUncorrected) << checked.output;
  EXPECT_THAT(checked.output, HasSubstr(" 2 differences,"));
  EXPECT_THAT(Rows(), IsOkAndHolds(rows));

  // What is gone has to wait until nothing is damaged.
  ASSERT_OK_AND_ASSIGN(checked, Check(src_, "", "-y"));
  EXPECT_EQ(checked.status, kCorrected) << checked.output;
  EXPECT_THAT(Rows(), IsOkAndHolds(rows - 2));
  ASSERT_OK_AND_ASSIGN(checked, Check(src_, "", "-y"));
  EXPECT_EQ(checked.status, kNoErrors) << checked.output;
  EXPECT_THAT(Rows(), IsOkAndHolds(rows - 3));
}

TEST_F(WholeSourceTest, ADamagedRowKeepsTheRows) {
  ASSERT_THAT(Bind(disk_), IsOk());
  ASSERT_THAT(WriteFile(dir_ + "/damaged", "damaged"), IsOk());
  ASSERT_THAT(WriteFile(dir_ + "/gone", "gone"), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_OK_AND_ASSIGN(int64_t rows, Rows());
  ASSERT_THAT(syscalls::unlink(dir_ + "/gone"), IsOk());
  ASSERT_THAT(RunSql("UPDATE inodes SET mtime_ns = 1000000000 WHERE id = "
                     "(SELECT inode FROM dentries WHERE name = "
                     "CAST('damaged' AS BLOB))"),
              IsOk());
  ASSERT_OK_AND_ASSIGN(Checked repaired, Check(src_, "", "-y"));
  EXPECT_THAT(repaired.output, HasSubstr("the cache has what dcfs never "
                                         "writes\n"));
  EXPECT_THAT(Rows(), IsOkAndHolds(rows));
}

}  // namespace
}  // namespace dcfs
