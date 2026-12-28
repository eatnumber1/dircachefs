// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// dcfs, which runs as root, asks the backing filesystem as the caller of each
// request: two unprivileged users own what they make through it, and are
// allowed and refused what a local filesystem allows and refuses them, by the
// mode, the owner, their groups and POSIX ACLs. Afterwards dcfs is root again.
// What a write or a chown leaves of the setid bits is
// guest/setid_diff_guest.cc's.
#include <fcntl.h>
#include <linux/posix_acl.h>
#include <sys/stat.h>

#include <cstddef>
#include <cstdint>
#include <ctime>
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
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/proc_file.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/posix_acl.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ContainerEq;
using ::testing::ElementsAre;
using ::testing::SizeIs;

constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kXattr = "user.k";
constexpr std::string_view kAccessAcl = "system.posix_acl_access";
constexpr std::string_view kDefaultAcl = "system.posix_acl_default";
constexpr mode_t kUmask = 022;
constexpr mode_t kReadWriteAll = 0666;
constexpr mode_t kEverything = 0777;
constexpr time_t kSomeTime = 1000000000;
constexpr uid_t kNoOwner = static_cast<uid_t>(-1);
constexpr gid_t kNoGroup = static_cast<gid_t>(-1);

Identity Alice() {
  return {
      .uid = kAliceUid, .gid = kAliceGid, .groups = {kAliceGid, kSharedGroup}};
}
Identity Bob() { return {.uid = kBobUid, .gid = kBobGid, .groups = {kBobGid}}; }
// Neither of them, and in no group of theirs.
Identity Carol() {
  constexpr uid_t kCarol = 1002;
  return {.uid = kCarol, .gid = kCarol, .groups = {kCarol}};
}

// "ok", or the errno's name.
std::string Outcome(const absl::Status &status) {
  if (status.ok()) return "ok";
  return ErrnoToErrorName(StatusToErrno(status));
}

// What `fn` comes to when `who` calls it.
std::string As(const Identity &who, absl::FunctionRef<absl::Status()> fn) {
  absl::StatusOr<std::string> outcome = InChild(
      [&]() -> absl::StatusOr<std::string> { return Outcome(fn()); }, who);
  return outcome.ok() ? *outcome : absl::StrCat("InChild: ", outcome.status());
}

absl::Status Create(const std::string &path, mode_t mode = kReadWriteAll) {
  return syscalls::open(path, O_CREAT | O_EXCL | O_WRONLY, mode).status();
}
absl::Status Read(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_RDONLY));
  char byte = 0;
  return BackingRead(fd, &byte, sizeof(byte)).status();
}
absl::Status Chown(const std::string &path, uid_t uid, gid_t gid) {
  return BackingFchownat(DirFd::kCwd, path, uid, gid, AT_SYMLINK_NOFOLLOW);
}
absl::Status SetTimes(const std::string &path) {
  constexpr timespec kTime = {.tv_sec = kSomeTime, .tv_nsec = 0};
  constexpr timespec kTimes[] = {kTime, kTime};
  return BackingUtimensat(DirFd::kCwd, path, kTimes, 0);
}
absl::Status Touch(const std::string &path) {
  return BackingUtimensat(DirFd::kCwd, path, nullptr, 0);
}
absl::Status SetXattr(const std::string &path) {
  constexpr uint8_t kValue[] = {'v'};
  return BackingSetxattr(path, kXattr, kValue, 0);
}
absl::StatusOr<std::vector<uint8_t>> Xattr(const std::string &path,
                                           std::string_view name) {
  constexpr size_t kRoom = 256;
  std::vector<uint8_t> value(kRoom);
  ASSIGN_OR_RETURN(size_t size,
                   BackingGetxattr(path, name, value.data(), value.size()));
  value.resize(size);
  return value;
}

// The user, group and mode of `path`: "1000:2000 644".
std::string OwnerAndMode(const std::string &path) {
  absl::StatusOr<struct stat> st =
      BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW);
  if (!st.ok()) return Outcome(st.status());
  return absl::StrFormat("%d:%d %o", st->st_uid, st->st_gid,
                         st->st_mode & kModeBits);
}

class CredentialsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    syscalls::umask(kUmask);
    ASSERT_THAT(Mkdir(source_), IsOk());
    ASSERT_THAT(MakeDirectory("/pub", 0, kEverything), IsOk());
    ASSERT_THAT(MakeDirectory("/sgid", kSharedGroup, S_ISGID | kEverything),
                IsOk());
    constexpr mode_t kOwnerAndGroup = 0770;
    ASSERT_THAT(MakeDirectory("/grp", kSharedGroup, kOwnerAndGroup), IsOk());
    ASSERT_THAT(MakeDirectory("/sticky", 0, S_ISVTX | kEverything), IsOk());
    ASSERT_THAT(WriteFile(Backing("/pub/root644"), "root\n"), IsOk());
    ASSERT_THAT(WriteFile(Backing("/pub/root666"), "root\n"), IsOk());
    ASSERT_THAT(syscalls::chmod(Backing("/pub/root666"), kReadWriteAll),
                IsOk());
    ASSERT_OK_AND_ASSIGN(
        mount_, StartDcfsMount({.source = source_,
                                .mountpoint = std::string(kMnt),
                                .cache_db = absl::StrCat("/cache/", name_)}));
    ASSERT_OK_AND_ASSIGN(before_, DaemonIdentity());
    ASSERT_THAT(before_, SizeIs(3));
  }

  // Whatever the users did, dcfs has its own identity back, and makes root's
  // objects root's.
  void TearDown() override {
    if (mount_ == nullptr) return;
    EXPECT_THAT(Create(Served("/pub/roots")), IsOk());
    ExpectOwnerAndMode("/pub/roots", "0:0 644");
    EXPECT_THAT(Mkdir(Served("/pub/roots_dir")), IsOk());
    ExpectOwnerAndMode("/pub/roots_dir", "0:0 755");
    EXPECT_THAT(DaemonIdentity(), IsOkAndHolds(ContainerEq(before_)));
    EXPECT_THAT(mount_->Unmount(), IsOk());
  }

  absl::Status MakeDirectory(std::string_view path, gid_t group, mode_t mode) {
    RETURN_IF_ERROR(Mkdir(Backing(path)));
    RETURN_IF_ERROR(Chown(Backing(path), 0, group));
    return syscalls::chmod(Backing(path), mode);
  }

  // The daemon's Uid, Gid and Groups lines: the real, effective, saved and
  // filesystem ids.
  absl::StatusOr<std::vector<std::string>> DaemonIdentity() const {
    ASSIGN_OR_RETURN(pid_t pid, mount_->Running());
    ASSIGN_OR_RETURN(std::string status,
                     ReadProcFile(absl::StrCat("/proc/", pid, "/status")));
    std::vector<std::string> lines;
    for (std::string_view line : absl::StrSplit(status, '\n')) {
      if (absl::StartsWith(line, "Uid:") || absl::StartsWith(line, "Gid:") ||
          absl::StartsWith(line, "Groups:")) {
        lines.emplace_back(line);
      }
    }
    return lines;
  }

  // On the backing filesystem and through dcfs.
  void ExpectOwnerAndMode(std::string_view path, std::string_view want) const {
    EXPECT_EQ(OwnerAndMode(Backing(path)), want) << path << ", backing";
    EXPECT_EQ(OwnerAndMode(Served(path)), want) << path << ", served";
  }
  void ExpectSize(std::string_view path, off_t want) const {
    for (const std::string &at : {Backing(path), Served(path)}) {
      ASSERT_OK_AND_ASSIGN(struct stat st, syscalls::stat(at));
      EXPECT_EQ(st.st_size, want) << at;
    }
  }
  // Whether the backing filesystem has it.
  bool Exists(std::string_view path) const {
    return syscalls::stat(Backing(path)).ok();
  }

  static std::string Served(std::string_view path) {
    return absl::StrCat(kMnt, path);
  }
  std::string Backing(std::string_view path) const {
    return absl::StrCat(source_, path);
  }

  std::string name_ =
      ::testing::UnitTest::GetInstance()->current_test_info()->name();
  std::string source_ = absl::StrCat(TestTmp(), "/", name_);
  std::unique_ptr<DaemonMount> absl_nullable mount_;
  std::vector<std::string> before_;
};

TEST_F(CredentialsTest, ANewObjectIsItsCallers) {
  EXPECT_EQ(As(Alice(), [] { return Create(Served("/pub/file")); }), "ok");
  ExpectOwnerAndMode("/pub/file", "1000:1000 644");
  EXPECT_EQ(As(Alice(), [] { return Mkdir(Served("/pub/dir")); }), "ok");
  ExpectOwnerAndMode("/pub/dir", "1000:1000 755");
  EXPECT_EQ(As(Alice(),
               [] {
                 return BackingMknodat(DirFd::kCwd, Served("/pub/fifo"),
                                       S_IFIFO | kReadWriteAll, 0);
               }),
            "ok");
  ExpectOwnerAndMode("/pub/fifo", "1000:1000 644");
  EXPECT_EQ(As(Alice(),
               [] { return syscalls::symlink("file", Served("/pub/link")); }),
            "ok");
  ExpectOwnerAndMode("/pub/link", "1000:1000 777");
  EXPECT_EQ(As(Bob(), [] { return WriteFile(Served("/pub/bobs"), "bob\n"); }),
            "ok");
  ExpectOwnerAndMode("/pub/bobs", "1001:1001 644");
}

// Its group is a new object's, of a user outside the group too, and a new
// directory is setgid itself.
TEST_F(CredentialsTest, ASetgidDirectoryGivesItsGroup) {
  EXPECT_EQ(As(Alice(), [] { return Mkdir(Served("/sgid/dir")); }), "ok");
  ExpectOwnerAndMode("/sgid/dir", "1000:2000 2755");
  EXPECT_EQ(As(Bob(), [] { return Create(Served("/sgid/file")); }), "ok");
  ExpectOwnerAndMode("/sgid/file", "1001:2000 644");
}

TEST_F(CredentialsTest, ASupplementaryGroupGivesAccess) {
  EXPECT_EQ(As(Alice(), [] { return Mkdir(Served("/grp/alices")); }), "ok");
  ExpectOwnerAndMode("/grp/alices", "1000:1000 755");
  EXPECT_EQ(As(Bob(), [] { return Mkdir(Served("/grp/bobs")); }), "EACCES");
}

TEST_F(CredentialsTest, AnOwnerGivesAFileToItsOwnGroupsOnly) {
  std::string own = Served("/pub/own");
  std::string bobs = Served("/pub/bobs");
  ASSERT_EQ(As(Alice(), [&] { return Create(own); }), "ok");
  ASSERT_EQ(As(Bob(), [&] { return Create(bobs); }), "ok");
  EXPECT_EQ(As(Alice(), [&] { return Chown(own, kNoOwner, kSharedGroup); }),
            "ok");
  ExpectOwnerAndMode("/pub/own", "1000:2000 644");
  EXPECT_EQ(As(Alice(), [&] { return Chown(own, kNoOwner, kBobGid); }),
            "EPERM");
  EXPECT_EQ(As(Alice(), [&] { return Chown(own, kBobUid, kNoGroup); }),
            "EPERM");
  EXPECT_EQ(As(Alice(), [&] { return Chown(bobs, kNoOwner, kSharedGroup); }),
            "EPERM");
  ExpectOwnerAndMode("/pub/own", "1000:2000 644");
  ExpectOwnerAndMode("/pub/bobs", "1001:1001 644");
}

TEST_F(CredentialsTest, OnlyAnOwnerChangesTheMode) {
  constexpr mode_t kMode = 0640;
  std::string own = Served("/pub/own");
  ASSERT_EQ(As(Alice(), [&] { return Create(own); }), "ok");
  EXPECT_EQ(As(Alice(), [&] { return syscalls::chmod(own, kMode); }), "ok");
  ExpectOwnerAndMode("/pub/own", "1000:1000 640");
  EXPECT_EQ(As(Alice(),
               [] { return syscalls::chmod(Served("/pub/root644"), kMode); }),
            "EPERM");
  ExpectOwnerAndMode("/pub/root644", "0:0 644");
}

TEST_F(CredentialsTest, ATruncateNeedsWritePermission) {
  constexpr off_t kSize = 100;
  constexpr off_t kRootsSize = 5;
  std::string own = Served("/pub/own");
  ASSERT_EQ(As(Alice(), [&] { return Create(own); }), "ok");
  EXPECT_EQ(As(Alice(), [&] { return BackingTruncate(own, kSize); }), "ok");
  ExpectSize("/pub/own", kSize);
  EXPECT_EQ(
      As(Alice(), [] { return BackingTruncate(Served("/pub/root644"), 0); }),
      "EACCES");
  ExpectSize("/pub/root644", kRootsSize);
}

// A given time needs the owner; the time now, only write permission.
TEST_F(CredentialsTest, WhoMaySetTheTimes) {
  std::string own = Served("/pub/own");
  ASSERT_EQ(As(Alice(), [&] { return Create(own); }), "ok");
  EXPECT_EQ(As(Alice(), [&] { return SetTimes(own); }), "ok");
  for (const std::string &path : {own, Backing("/pub/own")}) {
    ASSERT_OK_AND_ASSIGN(struct stat st, syscalls::stat(path));
    EXPECT_EQ(st.st_mtim.tv_sec, kSomeTime) << path;
  }
  EXPECT_EQ(As(Alice(), [] { return SetTimes(Served("/pub/root666")); }),
            "EPERM");
  EXPECT_EQ(As(Alice(), [] { return Touch(Served("/pub/root666")); }), "ok");
  EXPECT_EQ(As(Alice(), [] { return Touch(Served("/pub/root644")); }),
            "EACCES");
}

TEST_F(CredentialsTest, AUserXattrNeedsWritePermission) {
  std::string own = Served("/pub/own");
  ASSERT_EQ(As(Alice(), [&] { return Mkdir(own); }), "ok");
  EXPECT_EQ(As(Alice(), [&] { return SetXattr(own); }), "ok");
  EXPECT_THAT(Xattr(Backing("/pub/own"), kXattr),
              IsOkAndHolds(ElementsAre('v')));
  EXPECT_EQ(As(Alice(), [&] { return BackingRemovexattr(own, kXattr); }), "ok");
  EXPECT_EQ(As(Alice(), [] { return SetXattr(Served("/pub/root644")); }),
            "EACCES");
}

TEST_F(CredentialsTest, InAStickyDirectoryOnlyAnOwnerRemovesOrRenames) {
  std::string bobs = Served("/sticky/bobs");
  std::string moved = Served("/sticky/moved");
  EXPECT_EQ(As(Bob(), [&] { return Create(bobs); }), "ok");
  ExpectOwnerAndMode("/sticky/bobs", "1001:1001 644");
  EXPECT_EQ(As(Alice(), [&] { return syscalls::unlink(bobs); }), "EPERM");
  EXPECT_EQ(As(Alice(), [&] { return syscalls::rename(bobs, moved); }),
            "EPERM");
  EXPECT_TRUE(Exists("/sticky/bobs"));
  EXPECT_FALSE(Exists("/sticky/moved"));
  EXPECT_EQ(As(Bob(), [&] { return syscalls::rename(bobs, moved); }), "ok");
  EXPECT_EQ(As(Bob(), [&] { return syscalls::unlink(moved); }), "ok");
  EXPECT_FALSE(Exists("/sticky/moved"));
  std::string alices = Served("/sticky/alices");
  EXPECT_EQ(As(Alice(), [&] { return Mkdir(alices); }), "ok");
  EXPECT_EQ(As(Bob(), [&] { return syscalls::rmdir(alices); }), "EPERM");
  EXPECT_EQ(As(Alice(), [&] { return syscalls::rmdir(alices); }), "ok");
}

// With an ACL the mode's group bits are its mask, so a check of the mode alone
// gets every named entry wrong. Each is set through the mount, by its file's
// owner.
TEST_F(CredentialsTest, ANamedAclEntryDeniesAndGrants) {
  constexpr uint16_t kReadWrite = ACL_READ | ACL_WRITE;
  // By the mode bits bob may read this one, and by the ACL not.
  std::string denied = Served("/pub/denied");
  constexpr mode_t kDeniedMode = 0664;
  std::vector<uint8_t> deny_bob =
      PosixAcl({{.tag = ACL_USER_OBJ, .perm = kReadWrite},
                {.tag = ACL_USER, .perm = 0, .id = kBobUid},
                {.tag = ACL_GROUP_OBJ, .perm = ACL_READ},
                {.tag = ACL_MASK, .perm = kReadWrite},
                {.tag = ACL_OTHER, .perm = ACL_READ}});
  EXPECT_EQ(As(Alice(),
               [&]() -> absl::Status {
                 RETURN_IF_ERROR(WriteFile(denied, "secret\n"));
                 RETURN_IF_ERROR(syscalls::chmod(denied, kDeniedMode));
                 return BackingSetxattr(denied, kAccessAcl, deny_bob, 0);
               }),
            "ok");
  ExpectOwnerAndMode("/pub/denied", "1000:1000 664");
  EXPECT_EQ(As(Bob(), [&] { return Read(Backing("/pub/denied")); }), "EACCES");
  EXPECT_EQ(As(Bob(), [&] { return Read(denied); }), "EACCES");
  EXPECT_EQ(As(Alice(), [&] { return Read(denied); }), "ok");
  EXPECT_EQ(As(Carol(), [&] { return Read(denied); }), "ok");

  // By the mode bits he may not read this one, and by the ACL he may.
  std::string granted = Served("/pub/granted");
  constexpr mode_t kGrantedMode = 0640;
  std::vector<uint8_t> grant_bob =
      PosixAcl({{.tag = ACL_USER_OBJ, .perm = kReadWrite},
                {.tag = ACL_USER, .perm = ACL_READ, .id = kBobUid},
                {.tag = ACL_GROUP_OBJ, .perm = ACL_READ},
                {.tag = ACL_MASK, .perm = ACL_READ},
                {.tag = ACL_OTHER, .perm = 0}});
  ASSERT_THAT(WriteFile(granted, "secret\n"), IsOk());
  ASSERT_THAT(syscalls::chmod(granted, kGrantedMode), IsOk());
  ASSERT_THAT(BackingSetxattr(granted, kAccessAcl, grant_bob, 0), IsOk());
  ExpectOwnerAndMode("/pub/granted", "0:0 640");
  EXPECT_EQ(As(Bob(), [&] { return Read(Backing("/pub/granted")); }), "ok");
  EXPECT_EQ(As(Bob(), [&] { return Read(granted); }), "ok");
  EXPECT_EQ(As(Carol(), [&] { return Read(granted); }), "EACCES");
}

// New objects take their permissions from the parent's default ACL and the
// mode that was asked for, and not from the caller's umask; from that only
// where the parent has none.
TEST_F(CredentialsTest, ADefaultAclStandsInForTheUmask) {
  constexpr uint16_t kAll = ACL_READ | ACL_WRITE | ACL_EXECUTE;
  std::vector<uint8_t> everything =
      PosixAcl({{.tag = ACL_USER_OBJ, .perm = kAll},
                {.tag = ACL_GROUP_OBJ, .perm = kAll},
                {.tag = ACL_OTHER, .perm = kAll}});
  constexpr mode_t kStrictUmask = 027;
  EXPECT_EQ(
      As(Alice(),
         [&]() -> absl::Status {
           std::string parent = Served("/pub/default");
           RETURN_IF_ERROR(Mkdir(parent));
           RETURN_IF_ERROR(BackingSetxattr(parent, kDefaultAcl, everything, 0));
           RETURN_IF_ERROR(Create(absl::StrCat(parent, "/file")));
           RETURN_IF_ERROR(
               syscalls::mkdir(absl::StrCat(parent, "/dir"), kEverything));
           syscalls::umask(kStrictUmask);
           RETURN_IF_ERROR(Create(Served("/pub/file")));
           return syscalls::mkdir(Served("/pub/dir"), kEverything);
         }),
      "ok");
  ExpectOwnerAndMode("/pub/default/file", "1000:1000 666");
  ExpectOwnerAndMode("/pub/default/dir", "1000:1000 777");
  for (const std::string &dir :
       {Backing("/pub/default/dir"), Served("/pub/default/dir")}) {
    EXPECT_THAT(Xattr(dir, kDefaultAcl), IsOkAndHolds(ContainerEq(everything)))
        << dir;
  }
  ExpectOwnerAndMode("/pub/file", "1000:1000 640");
  ExpectOwnerAndMode("/pub/dir", "1000:1000 750");
}

}  // namespace
}  // namespace dcfs
