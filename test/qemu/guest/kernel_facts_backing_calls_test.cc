// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The kernel facts that the overloads of backing_syscalls.h with no Backing*
// twin (bedrock's test/bedrock/backing_syscalls_test.cc, backing_fd.h), their
// tests and the switch to a request's caller (dcfs/as_caller.cc) rest on,
// pinned: each test fails when its fact stops being true, so that a kernel
// update which changes one is noticed here. Kernel citations are path:symbol
// in Linux v7.3-rc7. Run in the guest as a qemu_cc_test on ext4; no dcfs is
// mounted.
#include <fcntl.h>
#include <linux/fs.h>  // IWYU pragma: keep (before stdio.h, whose macro counts)
#include <linux/fuse.h>
#include <linux/limits.h>
#include <linux/mount.h>
#include <linux/posix_acl.h>
#include <linux/posix_acl_xattr.h>
#include <linux/stat.h>
// include-cleaner looks for RENAME_* in <stdio.h>, not <cstdio>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <stdio.h>
#include <sys/inotify.h>
#include <sys/mount.h>
#include <sys/stat.h>

#include <array>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <future>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_fuse_backing_open.h"  // IWYU pragma: keep
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_release.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

constexpr mode_t kFileMode = 0600;
constexpr mode_t kChangedMode = 0640;
constexpr mode_t kDirMode = 0700;
constexpr mode_t kOpenDirMode = 0755;
constexpr time_t kAccessTime = 100;
constexpr time_t kModifyTime = 200;
// A name of this many bytes (NAME_MAX is 255).
constexpr size_t kLongNameLength = 200;
constexpr size_t kXattrListBuffer = 256;
// FUSE_INIT's flags2 are the upper 32 bits of the capability flags
// (include/uapi/linux/fuse.h: FUSE_INIT_EXT).
constexpr int kFlags2Shift = 32;
// At least FUSE_MIN_READ_BUFFER (fs/fuse/dev.c:fuse_dev_do_read).
constexpr size_t kFuseRequestBuffer = 1 << 17;

// A new directory of the test's disk, with a regular file "f" in it.
class BackingCallsFactsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(path_, MakeTempDirectory(TestTmp(), "facts"));
    ASSERT_OK_AND_ASSIGN(
        dir_, BackingOpenat(DirFd::Cwd(), path_, O_RDONLY | O_DIRECTORY));
    ASSERT_OK_AND_ASSIGN(file_,
                         BackingOpenat(dir_, "f", O_CREAT | O_RDWR, kFileMode));
  }

  std::string path_;
  FileDescriptor dir_;
  FileDescriptor file_;
};

// The calls that take a descriptor refuse an O_PATH one with EBADF:
// fs/xattr.c, fs/open.c and fs/utimes.c take it with fdget, which refuses a
// file with FMODE_PATH (fs/file.c:fdget passes FMODE_PATH to __fget_light);
// fchmodat and truncate by "/proc/self/fd/<n>" follow the magic link to the
// object (fs/proc/base.c:proc_pid_get_link), so they work. This is why
// backing_syscalls.h has the by-link forms.
TEST_F(BackingCallsFactsTest, TheFCallsRefuseAnOPathDescriptorAndTheLinkWorks) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor opath, BackingOpenat(dir_, "f", O_PATH));
  std::string link = ProcFdPath(opath);
  char buf[1];
  struct timespec times[2] = {};
  EXPECT_EQ(StatusToErrno(BackingFgetxattr(opath, "user.x", buf, 1).status()),
            EBADF);
  EXPECT_EQ(StatusToErrno(BackingFlistxattr(opath, buf, 1).status()), EBADF);
  EXPECT_EQ(StatusToErrno(BackingFchmod(opath, kChangedMode)), EBADF);
  EXPECT_EQ(StatusToErrno(BackingFutimens(opath, times)), EBADF);
  EXPECT_EQ(StatusToErrno(BackingFtruncate(opath, 0)), EBADF);

  EXPECT_THAT(BackingFchmodat(DirFd::Cwd(), link, kChangedMode, 0), IsOk());
  EXPECT_THAT(BackingTruncate(link, 0), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(file_));
  EXPECT_EQ(st.st_mode & 07777, kChangedMode);
}

// inotify_add_watch(2) with IN_ONLYDIR fails with ENOTDIR for a path that is
// not a directory: fs/notify/inotify/inotify_user.c:inotify_add_watch adds
// LOOKUP_DIRECTORY, which the path walk (fs/namei.c) refuses a file with. The
// path of an O_PATH directory's magic link is a directory.
TEST_F(BackingCallsFactsTest, InotifyOnlyDirRefusesAFileAndTakesADirectory) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor inotify, syscalls::inotify_init1(0));
  ASSERT_OK_AND_ASSIGN(FileDescriptor file, BackingOpenat(dir_, "f", O_PATH));
  ASSERT_OK_AND_ASSIGN(FileDescriptor dir,
                       BackingOpenat(dir_, ".", O_PATH | O_DIRECTORY));
  EXPECT_EQ(StatusToErrno(syscalls::inotify_add_watch(inotify, ProcFdPath(file),
                                                      IN_CREATE | IN_ONLYDIR)
                              .status()),
            ENOTDIR);
  EXPECT_THAT(syscalls::inotify_add_watch(inotify, ProcFdPath(dir),
                                          IN_CREATE | IN_ONLYDIR),
              IsOk());
}

// open_tree(2) with OPEN_TREE_CLONE opens a detached copy of the mount, a
// mount of its own with a mount id of its own (fs/namespace.c:vfs_open_tree
// calls open_detached_copy, whose copy is allocated by alloc_vfsmnt, which
// takes a new mnt_id from mnt_id_xa); without it the descriptor is on the
// mount it was made from (vfs_open_tree ends in dentry_open of the path).
// STATX_MNT_ID reports it (fs/stat.c:vfs_getattr_nosec).
TEST_F(BackingCallsFactsTest, OpenTreeCloneMakesAMountOfItsOwn) {
  auto mount_id = [](const FileDescriptor &fd) -> uint64_t {
    absl::StatusOr<struct statx> stx =
        BackingStatx(fd, "", AT_EMPTY_PATH, STATX_MNT_ID);
    EXPECT_THAT(stx, IsOk());
    return stx.ok() ? stx->stx_mnt_id : 0;
  };
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor copy,
      syscalls::open_tree(dir_, "", OPEN_TREE_CLONE | AT_EMPTY_PATH));
  ASSERT_OK_AND_ASSIGN(FileDescriptor same,
                       syscalls::open_tree(dir_, "", AT_EMPTY_PATH));
  EXPECT_NE(mount_id(copy), mount_id(dir_));
  EXPECT_EQ(mount_id(same), mount_id(dir_));
}

// The mount options in a task's mountinfo say of an idmapped mount that it is
// one (fs/proc_namespace.c:show_vfsmnt_opts), of an overlayfs too, which can be
// idmapped since Linux 7.3 (fs/overlayfs/super.c:ovl_fs_type, FS_ALLOW_IDMAP).
// A task that has another root since is not shown the mounts outside it
// (show_mountinfo), though it may hold a descriptor there.
TEST_F(BackingCallsFactsTest, MountinfoShowsAnIdMapToWhoeverReachesTheMount) {
  for (std::string_view leaf : {"lower", "upper", "work", "at"}) {
    ASSERT_THAT(BackingMkdirat(dir_, leaf, kDirMode), IsOk());
  }
  std::string at = absl::StrCat(path_, "/at");
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor proc,
      BackingOpenat(DirFd::Cwd(), "/proc", O_PATH | O_DIRECTORY));
  // Fields of a line of mountinfo (proc_pid_mountinfo(5)); the type is where it
  // is for a mount that has one optional field at most: none here has a peer.
  constexpr size_t kMountPoint = 4;
  constexpr size_t kOptions = 5;
  constexpr size_t kType = 7;
  // The options and the type of the topmost mount at `at`, the last listed,
  // after a chroot(2) to `root`.
  auto shown = [&](const std::string &root) {
    return InChild([&]() -> absl::StatusOr<std::string> {
      RETURN_IF_ERROR(syscalls::chroot(root));
      ASSIGN_OR_RETURN(FileDescriptor file,
                       BackingOpenat(proc, "self/mountinfo", O_RDONLY));
      ASSIGN_OR_RETURN(std::string mounts, ReadAllFromBacking(file));
      std::string topmost = "none";
      for (std::string_view line : absl::StrSplit(mounts, '\n')) {
        std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
        if (fields.size() <= kType || fields[kMountPoint] != at) continue;
        topmost = absl::StrCat(fields[kOptions], " ", fields[kType]);
      }
      return topmost;
    });
  };
  // Clones what is at `from` and mounts the clone at `at`, idmapped.
  auto idmap = [&](const std::string &from) -> absl::Status {
    ASSIGN_OR_RETURN(FileDescriptor userns, UserNamespaceMappingRootTo(1));
    ASSIGN_OR_RETURN(FileDescriptor tree,
                     syscalls::open_tree(DirFd::Cwd(), from, OPEN_TREE_CLONE));
    RETURN_IF_ERROR(IdmapDetachedMount(tree, userns));
    return syscalls::move_mount(tree, "", DirFd::Cwd(), at,
                                MOVE_MOUNT_F_EMPTY_PATH);
  };
  ASSERT_THAT(idmap(absl::StrCat(path_, "/lower")), IsOk());
  EXPECT_THAT(shown("/"), IsOkAndHolds("rw,relatime,idmapped ext4"));
  EXPECT_THAT(shown(absl::StrCat(path_, "/upper")), IsOkAndHolds("none"));
  ASSERT_THAT(BackingUmount2(at, 0), IsOk());

  std::string layers =
      absl::StrCat("lowerdir=", path_, "/lower,upperdir=", path_,
                   "/upper,workdir=", path_, "/work");
  ASSERT_THAT(BackingMount("overlay", at, "overlay", 0, layers.c_str()),
              IsOk());
  EXPECT_THAT(shown("/"), IsOkAndHolds("rw,relatime overlay"));
  ASSERT_OK_AND_ASSIGN(bool idmaps, KernelIsAtLeast(7, 3));
  absl::Status mapped = idmap(at);
  if (idmaps) {
    ASSERT_THAT(mapped, IsOk());
    EXPECT_THAT(shown("/"), IsOkAndHolds("rw,relatime,idmapped overlay"));
    ASSERT_THAT(BackingUmount2(at, 0), IsOk());
  } else {
    EXPECT_EQ(StatusToErrno(mapped), EINVAL) << mapped;
  }
  ASSERT_THAT(BackingUmount2(at, 0), IsOk());
}

// A rename between two mounts of one filesystem is EXDEV once both parents are
// found, before either name is looked up (fs/namei.c:do_renameat2, Linux
// 6.12.122 and 6.18.68; filename_renameat2, 7.3.9). A link looks up both names
// first: ENOENT, EEXIST, then EXDEV (do_linkat; filename_linkat).
TEST_F(BackingCallsFactsTest, ARenameOrLinkBetweenTwoMountsIsExdev) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor copy,
      syscalls::open_tree(dir_, "", OPEN_TREE_CLONE | AT_EMPTY_PATH));
  ASSERT_THAT(BackingMkdirat(dir_, "d", kDirMode), IsOk());
  for (std::string_view name : {"f", "d", "missing"}) {
    SCOPED_TRACE(name);
    EXPECT_EQ(StatusToErrno(BackingRenameat2(dir_, name, copy, "new", 0)),
              EXDEV);
    EXPECT_EQ(
        StatusToErrno(BackingRenameat2(dir_, name, copy, "f", RENAME_EXCHANGE)),
        EXDEV);
  }
  EXPECT_EQ(StatusToErrno(BackingLinkat(dir_, "missing", copy, "f", 0)),
            ENOENT);
  EXPECT_EQ(StatusToErrno(BackingLinkat(dir_, "f", copy, "f", 0)), EEXIST);
  EXPECT_EQ(StatusToErrno(BackingLinkat(dir_, "f", copy, "new", 0)), EXDEV);
}

// IN_DONT_FOLLOW on the path of a /proc/self/fd link watches the link's own
// inode, not the object (fs/notify/inotify/inotify_user.c:inotify_add_watch
// adds LOOKUP_FOLLOW only without it): the watch descriptor is another than
// the object's, which a second watch with no flag gets again (a watch
// descriptor is per inode, inotify_update_watch), and IN_ONLYDIR refuses the
// link, which is not a directory. So backing_syscalls.h refuses the flag.
TEST_F(BackingCallsFactsTest, InotifyDontFollowWatchesTheLinkNotTheObject) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor inotify, syscalls::inotify_init1(0));
  ASSERT_OK_AND_ASSIGN(FileDescriptor dir,
                       BackingOpenat(dir_, ".", O_PATH | O_DIRECTORY));
  std::string link = ProcFdPath(dir);
  ASSERT_OK_AND_ASSIGN(int object,
                       syscalls::inotify_add_watch(inotify, link, IN_CREATE));
  EXPECT_THAT(syscalls::inotify_add_watch(inotify, link, IN_DELETE),
              IsOkAndHolds(object));
  ASSERT_OK_AND_ASSIGN(
      int on_link,
      syscalls::inotify_add_watch(inotify, link, IN_CREATE | IN_DONT_FOLLOW));
  EXPECT_NE(on_link, object);
  EXPECT_EQ(
      StatusToErrno(syscalls::inotify_add_watch(
                        inotify, link, IN_CREATE | IN_DONT_FOLLOW | IN_ONLYDIR)
                        .status()),
      ENOTDIR);
}

// The xattr calls and utimensat succeed through an O_PATH descriptor's magic
// link (fs/xattr.c:path_setxattrat and the others, fs/utimes.c:do_utimes_path
// look the path up with LOOKUP_FOLLOW), as chmod and truncate do above.
TEST_F(BackingCallsFactsTest, TheXattrAndTimeCallsSucceedThroughTheLink) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor opath, BackingOpenat(dir_, "f", O_PATH));
  std::string link = ProcFdPath(opath);
  std::vector<uint8_t> value = {1, 2};
  ASSERT_THAT(BackingSetxattr(link, "user.facts", value, 0), IsOk());
  EXPECT_THAT(BackingGetxattr(link, "user.facts", nullptr, 0),
              IsOkAndHolds(value.size()));
  std::string list(kXattrListBuffer, '\0');
  ASSERT_OK_AND_ASSIGN(size_t listed,
                       BackingListxattr(link, list.data(), list.size()));
  EXPECT_NE(list.substr(0, listed).find("user.facts"), std::string::npos);
  ASSERT_THAT(BackingRemovexattr(link, "user.facts"), IsOk());
  EXPECT_EQ(
      StatusToErrno(BackingGetxattr(link, "user.facts", nullptr, 0).status()),
      ENODATA);
  struct timespec times[2] = {{.tv_sec = kAccessTime, .tv_nsec = 0},
                              {.tv_sec = kModifyTime, .tv_nsec = 0}};
  ASSERT_THAT(BackingUtimensat(DirFd::Cwd(), link, times, 0), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(file_));
  EXPECT_EQ(st.st_atim.tv_sec, kAccessTime);
  EXPECT_EQ(st.st_mtim.tv_sec, kModifyTime);
}

// Users of the cases below: the owner of "f", in another group than the file's,
// and one who is nobody to it.
constexpr uid_t kOwnerUid = 1000;
constexpr uid_t kStrangerUid = 4000;
constexpr gid_t kOwnGroup = 1000;
constexpr gid_t kFileGroup = 2000;

// Reading a user.* xattr needs the right to read the object, and reading one of
// another class needs none (fs/xattr.c:xattr_permission).
TEST_F(BackingCallsFactsTest, OnlyAUsersXattrNeedsTheRightToReadTheObject) {
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), path_, kOpenDirMode, 0), IsOk());
  std::string file = absl::StrCat(path_, "/f");
  std::vector<uint8_t> value = {1, 2};
  auto read = [&](std::string_view name) {
    absl::Status status =
        InChild(
            [&]() -> absl::StatusOr<std::string> {
              RETURN_IF_ERROR(BackingGetxattr(file, name, nullptr, 0).status());
              return std::string();
            },
            Identity{.uid = kStrangerUid, .gid = kOwnGroup, .groups = {}})
            .status();
    return StatusToErrno(status);
  };
  for (std::string_view name : {"user.facts", "security.facts"}) {
    ASSERT_THAT(BackingSetxattr(file, name, value, 0), IsOk());
  }
  EXPECT_EQ(read("user.facts"), EACCES);
  EXPECT_EQ(read("security.facts"), 0);
}

// Setting an access ACL sets the permission bits, and clears setgid as a chmod
// does for a caller outside the file's group without CAP_FSETID
// (fs/posix_acl.c:posix_acl_update_mode, fs/inode.c:in_group_or_capable).
TEST_F(BackingCallsFactsTest, AnAccessAclSetsTheModeAsAChmodDoes) {
  constexpr mode_t kSetgidMode = 02600;
  constexpr uint32_t kNoId = static_cast<uint32_t>(ACL_UNDEFINED_ID);
  constexpr size_t kMinimalEntries = 3;
  struct MinimalAcl {
    posix_acl_xattr_header header;
    std::array<posix_acl_xattr_entry, kMinimalEntries> entries;
  };
  // kChangedMode's.
  constexpr MinimalAcl kAcl = {
      .header = {.a_version = POSIX_ACL_XATTR_VERSION},
      .entries = {{{.e_tag = ACL_USER_OBJ,
                    .e_perm = ACL_READ | ACL_WRITE,
                    .e_id = kNoId},
                   {.e_tag = ACL_GROUP_OBJ, .e_perm = ACL_READ, .e_id = kNoId},
                   {.e_tag = ACL_OTHER, .e_perm = 0, .e_id = kNoId}}}};
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), path_, kOpenDirMode, 0), IsOk());
  std::string file = absl::StrCat(path_, "/f");
  ASSERT_THAT(BackingFchownat(DirFd::Cwd(), file, kOwnerUid, kFileGroup, 0),
              IsOk());
  for (gid_t group : {kOwnGroup, kFileGroup}) {
    ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), file, kSetgidMode, 0), IsOk());
    EXPECT_THAT(
        InChild(
            [&]() -> absl::StatusOr<std::string> {
              RETURN_IF_ERROR(BackingSetxattr(
                  file, "system.posix_acl_access",
                  std::bit_cast<std::array<uint8_t, sizeof(kAcl)>>(kAcl), 0));
              return std::string();
            },
            Identity{.uid = kOwnerUid, .gid = group, .groups = {}}),
        IsOk());
    ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(file_));
    EXPECT_EQ(st.st_mode & ALLPERMS,
              kChangedMode | (group == kFileGroup ? S_ISGID : 0u));
  }
}

// fchmodat2 and utimensat with an empty path and AT_EMPTY_PATH change the
// object of an O_PATH descriptor (fs/namei.c:path_init starts at it, and there
// is nothing to walk), when another file has its name and when it has none.
TEST_F(BackingCallsFactsTest, AnEmptyPathIsTheObjectWhateverItsNamesAre) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor opath, BackingOpenat(dir_, "f", O_PATH));
  ASSERT_THAT(BackingLinkat(dir_, "f", dir_, "second", 0), IsOk());
  ASSERT_THAT(BackingOpenat(dir_, "other", O_CREAT | O_RDWR, kFileMode),
              IsOk());
  ASSERT_THAT(BackingRenameat2(dir_, "other", dir_, "f", 0), IsOk());
  struct timespec times[] = {{.tv_sec = kAccessTime, .tv_nsec = 0},
                             {.tv_sec = kModifyTime, .tv_nsec = 0}};
  ASSERT_THAT(BackingFchmodat2(opath, "", kChangedMode, AT_EMPTY_PATH), IsOk());
  ASSERT_THAT(BackingUtimensat(opath, "", times, AT_EMPTY_PATH), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat object, BackingFstat(file_));
  EXPECT_EQ(object.st_nlink, 1u);
  EXPECT_EQ(object.st_mode & ALLPERMS, kChangedMode);
  EXPECT_EQ(object.st_mtim.tv_sec, kModifyTime);
  ASSERT_OK_AND_ASSIGN(struct stat at_its_name, BackingFstatat(dir_, "f"));
  EXPECT_EQ(at_its_name.st_mode & ALLPERMS, kFileMode);
  EXPECT_NE(at_its_name.st_mtim.tv_sec, kModifyTime);

  ASSERT_THAT(BackingUnlinkat(dir_, "second", 0), IsOk());
  std::swap(times[0], times[1]);
  ASSERT_THAT(BackingFchmodat2(opath, "", kFileMode, AT_EMPTY_PATH), IsOk());
  ASSERT_THAT(BackingUtimensat(opath, "", times, AT_EMPTY_PATH), IsOk());
  ASSERT_OK_AND_ASSIGN(object, BackingFstat(file_));
  EXPECT_EQ(object.st_nlink, 0u);
  EXPECT_EQ(object.st_mode & ALLPERMS, kFileMode);
  EXPECT_EQ(object.st_mtim.tv_sec, kAccessTime);
}

// fs/xattr.c:xattr_resolve_name looks for a handler of the name's prefix before
// any filesystem code runs: with none the call is EOPNOTSUPP, whatever the rest
// of the name, and with one a name that is the prefix alone is EINVAL.
TEST_F(BackingCallsFactsTest, ABarePrefixTellsWhetherXattrsHaveAHandler) {
  std::string link = ProcFdPath(file_);
  auto error_of = [&](std::string_view name) {
    return StatusToErrno(BackingGetxattr(link, name, nullptr, 0).status());
  };
  for (std::string_view prefix : {"user.", "trusted.", "security."}) {
    EXPECT_EQ(error_of(prefix), EINVAL) << prefix;
    EXPECT_EQ(error_of(absl::StrCat(prefix, "none")), ENODATA) << prefix;
  }
  for (std::string_view name :
       {"foo.", "foo.bar", "foo", "system.", "system.nonsense"}) {
    EXPECT_EQ(error_of(name), EOPNOTSUPP) << name;
  }
}

// The errnos of a chmod and a set of the times of `opath`'s object, by an empty
// path or by its magic link, from a thread at `uid`'s filesystem ids with no
// capability in effect.
absl::StatusOr<std::pair<int, int>> ChangeAs(uid_t uid,
                                             const FileDescriptor &opath,
                                             bool by_link) {
  auto change = [&]() -> absl::StatusOr<std::pair<int, int>> {
    RETURN_IF_ERROR(syscalls::setfsgid(uid));
    RETURN_IF_ERROR(syscalls::setfsuid(uid));
    ASSIGN_OR_RETURN(syscalls::CapabilitySets sets, syscalls::capget());
    sets.effective = {};
    RETURN_IF_ERROR(syscalls::capset(sets));
    struct timespec times[] = {{.tv_sec = kAccessTime, .tv_nsec = 0},
                               {.tv_sec = kModifyTime, .tv_nsec = 0}};
    if (by_link) {
      std::string link = ProcFdPath(opath);
      return std::pair(
          StatusToErrno(BackingFchmodat(DirFd::Cwd(), link, kChangedMode, 0)),
          StatusToErrno(BackingUtimensat(DirFd::Cwd(), link, times, 0)));
    }
    return std::pair(
        StatusToErrno(BackingFchmodat2(opath, "", kChangedMode, AT_EMPTY_PATH)),
        StatusToErrno(BackingUtimensat(opath, "", times, AT_EMPTY_PATH)));
  };
  return std::async(std::launch::async, change).get();
}

// With an empty path no directory is asked whether the caller may search it,
// where the path of the magic link begins at the root: with that closed to the
// caller, the owner's change goes through by the one and is EACCES by the
// other. The object is asked: nobody but its owner may change it, and nobody
// at all a symbolic link's mode (fs/attr.c:notify_change).
TEST_F(BackingCallsFactsTest, AnEmptyPathAsksNothingOfTheRoot) {
  constexpr uid_t kOwner = 1000;
  constexpr uid_t kOther = 1001;
  ASSERT_THAT(BackingMkdirat(dir_, "d", kDirMode), IsOk());
  ASSERT_THAT(BackingMknodat(dir_, "p", S_IFIFO | kFileMode, 0), IsOk());
  ASSERT_THAT(BackingSymlinkat("f", dir_, "s"), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat root, BackingFstatat(DirFd::Cwd(), "/"));
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), "/", kDirMode, 0), IsOk());
  absl::Cleanup reopen = [&] {
    EXPECT_THAT(BackingFchmodat(DirFd::Cwd(), "/", root.st_mode & ALLPERMS, 0),
                IsOk());
  };
  for (std::string_view name : {"f", "d", "p", "s"}) {
    SCOPED_TRACE(name);
    int of_mode = name == "s" ? EOPNOTSUPP : 0;
    ASSERT_THAT(
        BackingFchownat(dir_, name, kOwner, kOwner, AT_SYMLINK_NOFOLLOW),
        IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor opath,
                         BackingOpenat(dir_, name, O_PATH | O_NOFOLLOW));
    EXPECT_THAT(ChangeAs(kOwner, opath, /*by_link=*/true),
                IsOkAndHolds(testing::Pair(EACCES, EACCES)));
    EXPECT_THAT(
        ChangeAs(kOther, opath, /*by_link=*/false),
        IsOkAndHolds(testing::Pair(of_mode == 0 ? EPERM : of_mode, EPERM)));
    EXPECT_THAT(ChangeAs(kOwner, opath, /*by_link=*/false),
                IsOkAndHolds(testing::Pair(of_mode, 0)));
    ASSERT_OK_AND_ASSIGN(
        struct statx object,
        BackingStatx(opath, "", AT_EMPTY_PATH, STATX_BASIC_STATS));
    EXPECT_EQ(object.stx_mtime.tv_sec, kModifyTime);
    if (of_mode == 0) EXPECT_EQ(object.stx_mode & ALLPERMS, kChangedMode);
  }
}

// Opening the magic link of an O_PATH descriptor makes a descriptor with the
// access mode asked for, not the O_PATH one's (fs/proc/base.c:
// proc_pid_get_link returns the object's path, which the open goes on to open
// with the new flags, fs/open.c:do_dentry_open).
TEST_F(BackingCallsFactsTest, OpeningTheLinkGivesTheNewAccessMode) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor opath, BackingOpenat(dir_, "f", O_PATH));
  std::string link = ProcFdPath(opath);
  ASSERT_OK_AND_ASSIGN(FileDescriptor read_write,
                       BackingOpenat(DirFd::Cwd(), link, O_RDWR));
  ASSERT_OK_AND_ASSIGN(int flags, syscalls::fcntl<F_GETFL>(read_write));
  EXPECT_EQ(flags & O_ACCMODE, O_RDWR);
  EXPECT_THAT(BackingWrite(read_write, "x", 1), IsOkAndHolds(1u));
  ASSERT_OK_AND_ASSIGN(FileDescriptor read_only,
                       BackingOpenat(DirFd::Cwd(), link, O_RDONLY));
  ASSERT_OK_AND_ASSIGN(flags, syscalls::fcntl<F_GETFL>(read_only));
  EXPECT_EQ(flags & O_ACCMODE, O_RDONLY);
  EXPECT_EQ(StatusToErrno(BackingWrite(read_only, "x", 1).status()), EBADF);
  ASSERT_OK_AND_ASSIGN(flags, syscalls::fcntl<F_GETFL>(opath));
  EXPECT_EQ(flags & O_PATH, O_PATH);
}

// readlink(2) of a /proc/self/fd link is d_path of the object (fs/proc/base.c:
// do_proc_readlink: d_path into a PATH_MAX buffer, then up to PATH_MAX - 1
// bytes copied), so a path of PATH_MAX bytes or more is ENAMETOOLONG
// (fs/d_path.c:d_path), and the link of an O_PATH | O_NOFOLLOW symbolic link
// is the symbolic link's own path, not its target's.
TEST_F(BackingCallsFactsTest, ReadlinkOfTheLinkIsDPathAtMostPathMaxMinusOne) {
  std::string link = ProcFdPath(dir_);
  std::array<char, PATH_MAX> buffer = {};
  ASSERT_OK_AND_ASSIGN(
      size_t length,
      BackingReadlinkat(DirFd::Cwd(), link, buffer.data(), buffer.size()));
  std::string dir_path(buffer.data(), length);
  EXPECT_LT(dir_path.size(), static_cast<size_t>(PATH_MAX));

  ASSERT_THAT(BackingSymlinkat("f", dir_, "ln"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor symlink,
                       BackingOpenat(dir_, "ln", O_PATH | O_NOFOLLOW));
  ASSERT_OK_AND_ASSIGN(length,
                       BackingReadlinkat(DirFd::Cwd(), ProcFdPath(symlink),
                                         buffer.data(), buffer.size()));
  EXPECT_EQ(std::string(buffer.data(), length), dir_path + "/ln");

  // Directories under the test's, deep enough that the path of the last is
  // more than PATH_MAX bytes: each is reached by a relative open.
  std::string name(kLongNameLength, 'd');
  FileDescriptor deepest;
  size_t depth_bytes = dir_path.size();
  FileDescriptor parent;
  ASSERT_OK_AND_ASSIGN(parent, BackingOpenat(dir_, ".", O_PATH | O_DIRECTORY));
  while (depth_bytes < static_cast<size_t>(PATH_MAX)) {
    ASSERT_THAT(BackingMkdirat(parent, name, kDirMode), IsOk());
    ASSERT_OK_AND_ASSIGN(deepest,
                         BackingOpenat(parent, name, O_PATH | O_DIRECTORY));
    parent = std::move(deepest);
    depth_bytes += 1 + name.size();
  }
  EXPECT_EQ(StatusToErrno(BackingReadlinkat(DirFd::Cwd(), ProcFdPath(parent),
                                            buffer.data(), buffer.size())
                              .status()),
            ENAMETOOLONG);
}

// The two premises of backing_syscalls.h's refusal of O_NOFOLLOW and of
// O_CREAT with O_EXCL on a backing descriptor (fs/open.c:build_open_flags,
// which adds O_NOFOLLOW to O_CREAT | O_EXCL): an O_PATH | O_NOFOLLOW open of a
// /proc/self/fd link is of the link itself, a symbolic link of procfs with an
// inode and device of its own, and O_CREAT | O_EXCL on it is EEXIST.
TEST_F(BackingCallsFactsTest, NoFollowOpensTheLinkItself) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor opath, BackingOpenat(dir_, "f", O_PATH));
  std::string link = ProcFdPath(opath);
  ASSERT_OK_AND_ASSIGN(FileDescriptor of_link,
                       BackingOpenat(DirFd::Cwd(), link, O_PATH | O_NOFOLLOW));
  ASSERT_OK_AND_ASSIGN(struct stat link_stat, BackingFstat(of_link));
  ASSERT_OK_AND_ASSIGN(struct stat object_stat, BackingFstat(file_));
  EXPECT_TRUE(S_ISLNK(link_stat.st_mode));
  EXPECT_NE(link_stat.st_ino, object_stat.st_ino);
  EXPECT_NE(link_stat.st_dev, object_stat.st_dev);
  EXPECT_EQ(StatusToErrno(BackingOpenat(DirFd::Cwd(), link,
                                        O_RDWR | O_CREAT | O_EXCL, kFileMode)
                              .status()),
            EEXIST);
}

// What backing_syscalls.h's open accepts, on a /proc/self/fd link:
// O_CREAT without O_EXCL follows the link and opens the file that is there
// (fs/open.c:build_open_flags adds O_NOFOLLOW only for O_CREAT | O_EXCL, and
// fs/namei.c:do_open answers EEXIST only to an O_EXCL open of an existing
// entry), and O_TMPFILE on a directory's link makes an unnamed file on that
// directory's filesystem (fs/namei.c:do_tmpfile): no name, so no link.
TEST_F(BackingCallsFactsTest, CreateAloneAndTmpfileFollowTheLink) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor opath, BackingOpenat(dir_, "f", O_PATH));
  ASSERT_OK_AND_ASSIGN(FileDescriptor created,
                       BackingOpenat(DirFd::Cwd(), ProcFdPath(opath),
                                     O_RDONLY | O_CREAT, kFileMode));
  ASSERT_OK_AND_ASSIGN(struct stat created_stat, BackingFstat(created));
  ASSERT_OK_AND_ASSIGN(struct stat object_stat, BackingFstat(file_));
  EXPECT_EQ(created_stat.st_ino, object_stat.st_ino);
  EXPECT_EQ(created_stat.st_dev, object_stat.st_dev);

  ASSERT_OK_AND_ASSIGN(FileDescriptor dir,
                       BackingOpenat(dir_, ".", O_PATH | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(FileDescriptor unnamed,
                       BackingOpenat(DirFd::Cwd(), ProcFdPath(dir),
                                     O_TMPFILE | O_RDWR, kFileMode));
  ASSERT_OK_AND_ASSIGN(struct stat unnamed_stat, BackingFstat(unnamed));
  EXPECT_EQ(unnamed_stat.st_nlink, 0u);
  EXPECT_EQ(unnamed_stat.st_dev, object_stat.st_dev);
}

// FUSE passthrough registration, on a connection the test serves: the kernel
// offers FUSE_PASSTHROUGH in INIT's flags2 (fs/fuse/inode.c:fuse_send_init),
// and accepts it with max_stack_depth 1 (process_init_reply sets
// fc->passthrough when the flag is set and the depth is 1 up to
// FILESYSTEM_MAX_STACK_DEPTH, with no FUSE_WRITEBACK_CACHE). Then
// FUSE_DEV_IOC_BACKING_OPEN (fs/fuse/dev.c:fuse_dev_ioctl_backing_open) of a
// regular file on ext4 (stack depth 0, below 1) returns a backing id
// (fs/fuse/backing.c:fuse_backing_open: fuse_backing_id_alloc), of a
// directory EISDIR (d_is_dir, before the stack depth check), and of a
// descriptor that is not open EBADF (fget_raw).
TEST_F(BackingCallsFactsTest, FusePassthroughRegistersRegularFilesOnly) {
  ASSERT_OK_AND_ASSIGN(std::string mountpoint,
                       MakeTempDirectory(TestTmp(), "fuse"));
  ASSERT_OK_AND_ASSIGN(FileDescriptor device,
                       BackingOpenat(DirFd::Cwd(), "/dev/fuse", O_RDWR));
  std::string data = FuseMountData(device);
  ASSERT_THAT(BackingMount("facts-fuse", mountpoint, "fuse", 0, data.c_str()),
              IsOk());
  absl::Cleanup unmount = [&] {
    EXPECT_THAT(BackingUmount2(mountpoint, 0), IsOk());
  };

  std::vector<char> request(kFuseRequestBuffer);
  ASSERT_OK_AND_ASSIGN(size_t read_size,
                       BackingRead(device, request.data(), request.size()));
  ASSERT_GE(read_size, sizeof(fuse_in_header) + sizeof(fuse_init_in));
  std::span<const char> bytes(request);
  auto header = Load<fuse_in_header>(bytes);
  auto in = Load<fuse_init_in>(bytes.subspan(sizeof header));
  ASSERT_EQ(header.opcode, static_cast<uint32_t>(FUSE_INIT));
  ASSERT_NE(in.flags & FUSE_INIT_EXT, 0u);
  ASSERT_NE(
      (static_cast<uint64_t>(in.flags2) << kFlags2Shift) & FUSE_PASSTHROUGH,
      0u);
  struct {
    fuse_out_header header;
    fuse_init_out body;
  } reply = {};
  reply.header.len = sizeof reply;
  reply.header.unique = header.unique;
  reply.body.major = FUSE_KERNEL_VERSION;
  reply.body.minor = in.minor;
  reply.body.flags = FUSE_INIT_EXT;
  reply.body.flags2 = static_cast<uint32_t>(FUSE_PASSTHROUGH >> kFlags2Shift);
  reply.body.max_stack_depth = 1;
  ASSERT_THAT(BackingWrite(device, &reply, sizeof reply),
              IsOkAndHolds(sizeof reply));

  ASSERT_OK_AND_ASSIGN(int id,
                       BackingIoctl<FUSE_DEV_IOC_BACKING_OPEN>(device, file_));
  EXPECT_GT(id, 0);
  EXPECT_EQ(StatusToErrno(
                BackingIoctl<FUSE_DEV_IOC_BACKING_OPEN>(device, dir_).status()),
            EISDIR);
  FileDescriptor not_open;
  EXPECT_EQ(
      StatusToErrno(
          BackingIoctl<FUSE_DEV_IOC_BACKING_OPEN>(device, not_open).status()),
      EBADF);
}

// umask(2) takes the permission bits alone (kernel/sys.c:umask), so a caller's
// umask is given to it as it came.
TEST(UmaskFactsTest, OnlyThePermissionBitsAreKept) {
  constexpr mode_t kEveryBit = 07777;
  mode_t before = syscalls::umask(kEveryBit);
  EXPECT_EQ(syscalls::umask(before), S_IRWXU | S_IRWXG | S_IRWXO);
}

}  // namespace
}  // namespace dcfs
