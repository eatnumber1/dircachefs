// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the kernel does with a non-recursive clone of a mount, pinned: the
// facts dcfs will rely on when it reads the backing only through
// open_tree(OPEN_TREE_CLONE) of SOURCE, made in a mount namespace of its own
// whose mounts are private (docs/plan/notes/clone-of-source-plan-2026-12-15.md,
// "Kernel facts to pin first", C1-C8, and russ's answer to its Q1,
// 2026-12-15). Each test fails when its fact stops being true, so that a
// kernel update which changes one is noticed here and not in the field.
//
// Kernel citations are path:symbol in Linux v6.18, the guest's kernel, unless
// a test names another version. Run in the guest as a qemu_cc_test on ext4,
// xfs and btrfs (test/qemu/BUILD.bazel "kernel_facts_clone_test"); no dcfs is
// mounted.
//
// SOURCE here is a bind mount, made by the fixture, of a directory of the
// test's disk (vdb): a mount of the filesystem under test that the test owns,
// so that it can be made shared, remounted and unmounted without touching the
// mount of TEST_TMPDIR. The guest's own mounts are private (guest/init makes
// none shared), so a mount propagates only where a test makes it.
//
// Nothing here waits for anything: each fact follows from syscalls that have
// returned. A namespace is entered and left by a thread that ends before the
// test goes on (test/qemu/guest/source_clone.h).

#include <asm-generic/errno.h>
#include <fcntl.h>
#include <linux/limits.h>
#include <linux/magic.h>
#include <sched.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/utsname.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <future>
#include <optional>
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
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/dirents.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/file_handle.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/source_clone.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Contains;
using ::testing::Not;
using ::testing::StartsWith;

// The file a tmpfs mounted by MountTmpfs holds, which only a path through
// that tmpfs reaches.
constexpr std::string_view kOnTmpfs = "on_tmpfs";
// The handle's size is at most MAX_HANDLE_SZ (name_to_handle_at(2)).
constexpr size_t kMaxHandleBytes = 128;

// The errno of fstatat(2) of `path` under `dir` (not following a last
// symlink), 0 when it is there.
int StatErrno(DirFd dir, std::string_view path) {
  return StatusToErrno(BackingFstatat(dir, path, AT_SYMLINK_NOFOLLOW).status());
}

// The mount ids of the calling thread's namespace, from the first field of
// each line of /proc/thread-self/mountinfo (proc_pid_mountinfo(5)).
absl::StatusOr<std::vector<uint64_t>> ListedMountIds() {
  ASSIGN_OR_RETURN(std::string text,
                   ReadFileToString("/proc/thread-self/mountinfo"));
  std::vector<uint64_t> ids;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    std::string_view first = *absl::StrSplit(line, ' ').begin();
    uint64_t id = 0;
    if (!absl::SimpleAtoi(first, &id)) {
      return absl::InternalError(absl::StrCat("no mount id in: ", line));
    }
    ids.push_back(id);
  }
  return ids;
}

// Mounts a tmpfs on `path` and writes kOnTmpfs in it.
absl::Status MountTmpfs(std::string_view path) {
  RETURN_IF_ERROR(BackingMount("tmpfs", path, "tmpfs", 0, nullptr));
  return WriteFile(absl::StrCat(path, "/", kOnTmpfs));
}

// Makes the mount at `path` shared: a peer group of its own, to which a mount
// made below it propagates (mount(8), --make-shared).
absl::Status MakeShared(std::string_view path) {
  return BackingMount(nullptr, path, nullptr, MS_SHARED, nullptr);
}

// The running kernel's major and minor version, from its release.
absl::StatusOr<std::pair<int, int>> KernelSeries() {
  ASSIGN_OR_RETURN(struct utsname names, syscalls::uname());
  std::vector<std::string_view> parts =
      absl::StrSplit(names.release, absl::ByAnyChar(".-"));
  std::array<int, 2> version = {0, 0};
  for (size_t i = 0; i < version.size(); ++i) {
    if (i >= parts.size() || !absl::SimpleAtoi(parts[i], &version.at(i))) {
      return absl::InternalError(
          absl::StrCat("no major.minor in the release ", names.release));
    }
  }
  return std::pair(version[0], version[1]);
}

// The access time of `name` in `dir`.
absl::StatusOr<absl::Time> AccessTime(const FileDescriptor &dir,
                                      std::string_view name) {
  ASSIGN_OR_RETURN(struct stat st,
                   BackingFstatat(dir, name, AT_SYMLINK_NOFOLLOW));
  return absl::TimeFromTimespec(st.st_atim);
}

// Sets it to one long past, and returns that.
absl::StatusOr<absl::Time> MakeAccessTimeOld(const FileDescriptor &dir,
                                             std::string_view name) {
  // chosen: a time well before any test runs.
  constexpr absl::Time kOld = absl::FromUnixSeconds(1'000'000);
  std::array times = {absl::ToTimespec(kOld),
                      timespec{.tv_sec = 0, .tv_nsec = UTIME_OMIT}};
  RETURN_IF_ERROR(
      BackingUtimensat(dir, name, times.data(), AT_SYMLINK_NOFOLLOW));
  return kOld;
}

// Reads the symlink `name` in `dir`, or lists it if it is a directory.
absl::Status ReadLinkOrList(const FileDescriptor &dir, std::string_view name) {
  std::array<char, PATH_MAX> buffer = {};
  absl::Status read =
      BackingReadlinkat(dir, name, buffer.data(), buffer.size()).status();
  if (StatusToErrno(read) != EINVAL) return read;
  return ListDirectory(absl::StrCat(ProcFdPath(dir), "/", name)).status();
}

// The inode numbers that a listing gives for "." and "..".
struct DotNumbers {
  std::optional<uint64_t> self = std::nullopt;
  std::optional<uint64_t> parent = std::nullopt;
};

void NoteDots(const Dirent &dirent, DotNumbers &dots) {
  if (dirent.name == ".") dots.self = dirent.ino;
  if (dirent.name == "..") dots.parent = dirent.ino;
}

absl::StatusOr<DotNumbers> DotsOf(const FileDescriptor &dir) {
  DotNumbers dots;
  // chosen: more than the few names of a directory here need.
  constexpr size_t kBufferBytes = 4096;
  alignas(uint64_t) std::array<char, kBufferBytes> buffer = {};
  for (ssize_t got = 1; got > 0;) {
    ASSIGN_OR_RETURN(got, BackingGetdents64(dir, buffer.data(), buffer.size()));
    RETURN_IF_ERROR(ForEveryDirent(
        std::span<const char>(buffer).first(static_cast<size_t>(got)),
        [&](const Dirent &dirent) { NoteDots(dirent, dots); }));
  }
  return dots;
}

class CloneFactsTest : public ::testing::Test {
 protected:
  // The test's directory on vdb holds src/, which the fixture bind-mounts on
  // Source(), a directory of the guest's tmpfs /tmp. src/ holds `covered/own`
  // (a directory a test mounts over, and a file of it) and `file`.
  void SetUp() override {
    base_ = absl::StrCat(
        TestTmp(), "/",
        ::testing::UnitTest::GetInstance()->current_test_info()->name());
    ASSERT_THAT(Mkdir(base_), IsOk());
    ASSERT_THAT(Mkdir(Src()), IsOk());
    ASSERT_THAT(Mkdir(absl::StrCat(Src(), "/covered")), IsOk());
    ASSERT_THAT(WriteFile(absl::StrCat(Src(), "/covered/own")), IsOk());
    ASSERT_THAT(WriteFile(absl::StrCat(Src(), "/file")), IsOk());
    ASSERT_OK_AND_ASSIGN(mounts_, MakeTempDirectory("/tmp", "clone_facts"));
    ASSERT_THAT(Mkdir(Source()), IsOk());
    ASSERT_THAT(
        BackingMount(Src().c_str(), Source(), nullptr, MS_BIND, nullptr),
        IsOk());
    source_mounted_ = true;
  }

  // MNT_DETACH takes the mounts a test made below Source() with it.
  void TearDown() override {
    if (source_mounted_) {
      EXPECT_THAT(BackingUmount2(Source(), MNT_DETACH), IsOk());
    }
    RemoveAll(mounts_);
    RemoveAll(base_);
  }

  std::string Src() const { return absl::StrCat(base_, "/src"); }
  std::string Source() const { return absl::StrCat(mounts_, "/source"); }
  std::string Covered() const { return absl::StrCat(Source(), "/covered"); }

  std::string base_;
  std::string mounts_;
  bool source_mounted_ = false;
};

// C1. A clone without AT_RECURSIVE is of SOURCE's mount alone:
// fs/namespace.c:__do_loopback calls clone_mnt for it, and copy_tree, which
// takes the mounts below, only with AT_RECURSIVE (vfs_open_tree,
// open_detached_copy, get_detached_copy). At the name of a directory the host
// has a mount on, the clone shows the directory itself, on SOURCE's
// filesystem and mount. The recursive clone, made from the same mounts, shows
// them.
TEST_F(CloneFactsTest, ANonRecursiveCloneShowsTheDirectoriesBelowItsMounts) {
  std::string on_vdc = absl::StrCat(Source(), "/on_vdc");
  ASSERT_THAT(Mkdir(on_vdc), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(on_vdc, "/own")), IsOk());
  ASSERT_THAT(MountTmpfs(Covered()), IsOk());
  ASSERT_THAT(BackingMount("/dev/vdc", on_vdc, "ext4", 0, nullptr), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(on_vdc, "/on_vdc")), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor clone, CloneOf(Source()));
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, OpenRoot(clone));

  EXPECT_EQ(StatErrno(root, "covered/own"), 0);
  EXPECT_EQ(StatErrno(root, absl::StrCat("covered/", kOnTmpfs)), ENOENT);
  EXPECT_EQ(StatErrno(root, "on_vdc/own"), 0);
  EXPECT_EQ(StatErrno(root, "on_vdc/on_vdc"), ENOENT);
  ASSERT_OK_AND_ASSIGN(struct stat of_root, BackingFstat(root));
  ASSERT_OK_AND_ASSIGN(struct stat of_covered,
                       BackingFstatat(root, "covered", AT_SYMLINK_NOFOLLOW));
  ASSERT_OK_AND_ASSIGN(struct stat of_src, BackingFstatat(DirFd::kCwd, Src()));
  EXPECT_EQ(of_root.st_dev, of_src.st_dev);
  EXPECT_EQ(of_covered.st_dev, of_src.st_dev);
  ASSERT_OK_AND_ASSIGN(uint64_t root_mount, MountId(root, ""));
  EXPECT_THAT(MountId(root, "covered"), IsOkAndHolds(root_mount));
  EXPECT_THAT(MountId(root, "on_vdc"), IsOkAndHolds(root_mount));

  ASSERT_OK_AND_ASSIGN(FileDescriptor recursive,
                       CloneOf(Source(), AT_RECURSIVE));
  ASSERT_OK_AND_ASSIGN(FileDescriptor recursive_root, OpenRoot(recursive));
  EXPECT_EQ(StatErrno(recursive_root, absl::StrCat("covered/", kOnTmpfs)), 0);
  EXPECT_EQ(StatErrno(recursive_root, "on_vdc/on_vdc"), 0);
}

// A listing's ".." is the directory's parent on its filesystem, not the
// mount's: fs/ext4/dir.c:ext4_readdir and fs/xfs/xfs_dir2_readdir.c give the
// one on the disk, and include/linux/fs.h:dir_emit_dotdot (btrfs) d_parent's.
// So the root of a bind mount of a directory, and that of its clone, has a
// ".." other than itself, and a filesystem's own root is its own parent.
TEST_F(CloneFactsTest, OnlyAFilesystemsRootIsItsOwnParent) {
  ASSERT_OK_AND_ASSIGN(struct stat above,
                       BackingFstatat(DirFd::kCwd, base_, AT_SYMLINK_NOFOLLOW));
  ASSERT_OK_AND_ASSIGN(FileDescriptor clone, CloneOf(Source()));
  ASSERT_OK_AND_ASSIGN(FileDescriptor directory, OpenRoot(clone));
  ASSERT_OK_AND_ASSIGN(DotNumbers of_directory, DotsOf(directory));
  EXPECT_EQ(of_directory.parent, above.st_ino);
  ASSERT_OK_AND_ASSIGN(struct stat directory_stat, BackingFstat(directory));
  EXPECT_EQ(of_directory.self, directory_stat.st_ino);
  EXPECT_NE(above.st_ino, directory_stat.st_ino);

  // The disk is mounted there (guest/init).
  ASSERT_OK_AND_ASSIGN(FileDescriptor whole_clone, CloneOf(TestTmp()));
  ASSERT_OK_AND_ASSIGN(FileDescriptor whole, OpenRoot(whole_clone));
  ASSERT_OK_AND_ASSIGN(DotNumbers of_whole, DotsOf(whole));
  ASSERT_OK_AND_ASSIGN(struct stat whole_stat, BackingFstat(whole));
  EXPECT_EQ(of_whole.self, whole_stat.st_ino);
  EXPECT_EQ(of_whole.parent, whole_stat.st_ino);
}

// C2. The clone's descriptor is O_PATH (fs/namespace.c:open_detached_copy
// opens it with dentry_open(path, O_PATH, ...)), and so no mount descriptor
// for open_by_handle_at(2): fs/fhandle.c:get_path_anchor takes the descriptor
// with fdget, which does not return an O_PATH file (fs/file.c:fdget), and
// answers EBADF. A directory opened in the clone is one, and a handle decodes
// on the clone's mount.
TEST_F(CloneFactsTest, TheCloneIsAnOPathDescriptor) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor clone, CloneOf(Source()));
  ASSERT_OK_AND_ASSIGN(int status_flags, syscalls::fcntl<F_GETFL>(clone));
  EXPECT_EQ(status_flags & O_PATH, O_PATH);
  std::array<unsigned char, sizeof(file_handle) + kMaxHandleBytes> buffer = {};
  auto *handle = reinterpret_cast<file_handle *>(&buffer.front());
  handle->handle_bytes = kMaxHandleBytes;
  int host_mount = 0;
  ASSERT_THAT(
      BackingNameToHandleAt(DirFd::kCwd, absl::StrCat(Source(), "/file"),
                            *handle, host_mount),
      IsOk());

  EXPECT_EQ(
      StatusToErrno(BackingOpenByHandleAt(clone, *handle, O_RDONLY).status()),
      EBADF);
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, OpenRoot(clone));
  ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                       BackingOpenByHandleAt(root, *handle, O_RDONLY));
  ASSERT_OK_AND_ASSIGN(uint64_t root_mount, MountId(root, ""));
  EXPECT_THAT(MountId(file, ""), IsOkAndHolds(root_mount));
}

// C2. Closing the clone's descriptor unmounts the detached tree
// (fs/file_table.c:__fput calls fs/namespace.c:dissolve_on_fput for a file
// open_detached_copy marked FMODE_NEED_UNMOUNT), lazily: a directory still
// open in it keeps reading and writing.
TEST_F(CloneFactsTest, ADirectoryOpenInTheCloneOutlivesTheClonesDescriptor) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor clone, CloneOf(Source()));
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, OpenRoot(clone));

  ASSERT_THAT(syscalls::close(std::move(clone)), IsOk());

  EXPECT_EQ(StatErrno(root, "file"), 0);
  EXPECT_THAT(BackingOpenat(root, "made_after_close",
                            O_CREAT | O_EXCL | O_WRONLY, 0644),
              IsOk());
  EXPECT_EQ(StatErrno(DirFd::kCwd, absl::StrCat(Src(), "/made_after_close")),
            0);
}

// C3. The clone lives in an anonymous namespace of its own
// (fs/namespace.c:get_detached_copy), and /proc/thread-self/mountinfo lists
// the reader's namespace only (fs/proc_namespace.c:mounts_open_common): the
// clone is not there, SOURCE's own mount is. What reads the mount table
// (ForcedReadOnly, BackingStackDepth) must be given SOURCE's descriptor.
TEST_F(CloneFactsTest, TheCloneIsNotInMountinfo) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor clone, CloneOf(Source()));
  ASSERT_OK_AND_ASSIGN(uint64_t clone_mount, MountId(clone, ""));
  ASSERT_OK_AND_ASSIGN(uint64_t source_mount, MountId(DirFd::kCwd, Source()));

  ASSERT_OK_AND_ASSIGN(std::vector<uint64_t> listed, ListedMountIds());
  EXPECT_THAT(listed, Contains(source_mount));
  EXPECT_THAT(listed, Not(Contains(clone_mount)));
}

// The optional fields of the mountinfo line of mount `id` in the calling
// thread's namespace (proc_pid_mountinfo(5): those between the mount options
// and the "-" separator), such as "shared:N" for a mount in peer group N.
absl::StatusOr<std::vector<std::string>> OptionalFields(uint64_t id) {
  ASSIGN_OR_RETURN(std::string text,
                   ReadFileToString("/proc/thread-self/mountinfo"));
  std::string prefix = absl::StrCat(id, " ");
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    if (!absl::StartsWith(line, prefix)) continue;
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    // chosen: the six fixed fields before the optional ones (mount id,
    // parent id, major:minor, root, mount point, mount options).
    constexpr size_t kFixedFields = 6;
    std::vector<std::string> optional;
    for (size_t i = kFixedFields; i < fields.size() && fields[i] != "-"; ++i) {
      optional.emplace_back(fields[i]);
    }
    return optional;
  }
  return absl::NotFoundError(absl::StrCat("no mount ", id, " in mountinfo"));
}

// C4(a). A clone of a shared mount joins its peer group
// (fs/namespace.c:clone_mnt with no CL_PRIVATE keeps the group id), and
// mount_setattr(2) with MS_PRIVATE takes it out (fs/pnode.c:
// change_mnt_propagation). The clones are moved onto directories of the
// host's namespace, where mountinfo shows their propagation
// (fs/proc_namespace.c:show_mountinfo prints "shared:N" for a shared mount).
TEST_F(CloneFactsTest, MountSetattrPrivateTakesTheCloneOutOfThePeerGroup) {
  ASSERT_THAT(MakeShared(Source()), IsOk());
  std::string attached_private = absl::StrCat(mounts_, "/attached_private");
  std::string attached_shared = absl::StrCat(mounts_, "/attached_shared");
  ASSERT_THAT(Mkdir(attached_private), IsOk());
  ASSERT_THAT(Mkdir(attached_shared), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor made_private, CloneOf(Source()));
  ASSERT_THAT(MakePrivate(made_private), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor left_shared, CloneOf(Source()));
  ASSERT_THAT(syscalls::move_mount(made_private, "", DirFd::kCwd,
                                   attached_private, MOVE_MOUNT_F_EMPTY_PATH),
              IsOk());
  absl::Cleanup detach_private = [&attached_private] {
    EXPECT_THAT(BackingUmount2(attached_private, MNT_DETACH), IsOk());
  };
  ASSERT_THAT(syscalls::move_mount(left_shared, "", DirFd::kCwd,
                                   attached_shared, MOVE_MOUNT_F_EMPTY_PATH),
              IsOk());
  absl::Cleanup detach_shared = [&attached_shared] {
    EXPECT_THAT(BackingUmount2(attached_shared, MNT_DETACH), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(uint64_t private_id,
                       MountId(DirFd::kCwd, attached_private));
  ASSERT_OK_AND_ASSIGN(uint64_t shared_id,
                       MountId(DirFd::kCwd, attached_shared));

  EXPECT_THAT(OptionalFields(private_id),
              IsOkAndHolds(Not(Contains(StartsWith("shared:")))));
  EXPECT_THAT(OptionalFields(shared_id),
              IsOkAndHolds(Contains(StartsWith("shared:"))));
}

// The one kernel series that propagates a host mount into a clone in an
// anonymous namespace: fs/pnode.h:IS_MNT_NEW skips it to v6.14 and
// fs/pnode.c:need_secondary from v6.16 (the commits:
// docs/plan/notes/clone-of-source-plan-2026-12-15.md, section 2, C4). Whether
// a 6.15.y release has the v6.16 skip is not known: the tree read has no
// stable tags.
constexpr std::pair<int, int> kPropagatingSeries = {6, 15};

// C4(b). Without mount_setattr, a clone of a shared mount is a peer of it
// (C4(a)), yet a mount the host makes below SOURCE afterwards reaches it only
// on kPropagatingSeries: there, the window between open_tree and mount_setattr
// that russ's Q1 answer closes by cloning in a namespace whose mounts are
// private (the tests after this one).
TEST_F(CloneFactsTest, AHostMountReachesACloneWithoutMountSetattrOnlyOn615) {
  ASSERT_THAT(MakeShared(Source()), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor clone, CloneOf(Source()));
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, OpenRoot(clone));
  absl::StatusOr<std::pair<int, int>> series = KernelSeries();
  ASSERT_THAT(series, IsOk());
  bool propagates = *series == kPropagatingSeries;

  ASSERT_THAT(MountTmpfs(Covered()), IsOk());

  EXPECT_EQ(StatErrno(root, absl::StrCat("covered/", kOnTmpfs)),
            propagates ? 0 : ENOENT);
}

// Q1, the mechanism: a new namespace's copy of a shared mount is its peer
// (fs/namespace.c:copy_mnt_ns), so a mount the host makes below SOURCE later
// is propagated into the namespace. The next test shows that making the
// namespace's mounts private stops it.
TEST_F(CloneFactsTest, ANamespacesCopyOfASharedMountGetsTheHostsLaterMounts) {
  ASSERT_THAT(MakeShared(Source()), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor ns, NewNamespace(/*make_private=*/false));
  ASSERT_OK_AND_ASSIGN(FileDescriptor copy, InNamespace(ns, [&] {
                         return BackingOpenat(DirFd::kCwd, Source(),
                                              O_PATH | O_DIRECTORY);
                       }));

  ASSERT_THAT(MountTmpfs(Covered()), IsOk());

  EXPECT_EQ(StatErrno(copy, absl::StrCat("covered/", kOnTmpfs)), 0);
}

// Q1 (russ, 2026-12-15: dcfs enters its own mount namespace with propagation
// private before it clones): a mount the host makes below SOURCE afterwards
// reaches neither the namespace's copy of SOURCE's mount nor a clone made in
// the namespace, even with no mount_setattr. A private mount has no group id
// (fs/pnode.c:change_mnt_propagation), so clone_mnt gives its clone none
// either, and neither is a peer of the host's mount; this holds on every
// kernel, v6.15 included (the test before last).
TEST_F(CloneFactsTest, InAPrivateNamespaceAHostMountReachesNoCopyAndNoClone) {
  ASSERT_THAT(MakeShared(Source()), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor ns, NewNamespace(/*make_private=*/true));
  ASSERT_OK_AND_ASSIGN(FileDescriptor copy, InNamespace(ns, [&] {
                         return BackingOpenat(DirFd::kCwd, Source(),
                                              O_PATH | O_DIRECTORY);
                       }));
  ASSERT_OK_AND_ASSIGN(FileDescriptor clone,
                       InNamespace(ns, [&] { return CloneOf(Source()); }));
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, OpenRoot(clone));

  ASSERT_THAT(MountTmpfs(Covered()), IsOk());

  EXPECT_EQ(StatErrno(copy, absl::StrCat("covered/", kOnTmpfs)), ENOENT);
  EXPECT_EQ(StatErrno(root, "covered/own"), 0);
  EXPECT_EQ(StatErrno(root, absl::StrCat("covered/", kOnTmpfs)), ENOENT);
}

// Q1 as dcfs makes it (CloneSource): a thread enters a namespace of
// its own whose mounts it makes private (unshare, with CLONE_FS so that
// setns may move it), clones SOURCE there with no mount_setattr, and goes
// back with setns(2). Back, it is in the namespace it came from, with its
// working directory reset to that namespace's root
// (fs/namespace.c:mntns_install sets nsproxy->mnt_ns, then pwd and root to
// the root), the clone reads and writes (a detached mount outlives the
// namespace while a descriptor holds it: fs/namespace.c:dissolve_on_fput),
// and a mount the host makes later below its shared SOURCE never appears in
// the clone (fs/pnode.c:change_mnt_propagation). Linux v6.18.
TEST_F(CloneFactsTest, ACloneMadeInAPrivateNamespaceOutlivesTheReturn) {
  ASSERT_THAT(MakeShared(Source()), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat host,
                       BackingFstatat(DirFd::kCwd, "/proc/thread-self/ns/mnt"));
  struct Back {
    FileDescriptor root;
    ino_t ns = 0;
    std::string cwd;
  };
  absl::StatusOr<Back> back =
      std::async(std::launch::async, [&]() -> absl::StatusOr<Back> {
        ASSIGN_OR_RETURN(
            FileDescriptor home,
            BackingOpenat(DirFd::kCwd, "/proc/thread-self/ns/mnt", O_RDONLY));
        RETURN_IF_ERROR(syscalls::unshare(CLONE_FS | CLONE_NEWNS));
        RETURN_IF_ERROR(syscalls::chdir(Source()));
        RETURN_IF_ERROR(
            BackingMount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr));
        ASSIGN_OR_RETURN(FileDescriptor clone, CloneOf(Source()));
        ASSIGN_OR_RETURN(FileDescriptor root, OpenRoot(clone));
        RETURN_IF_ERROR(syscalls::setns(home, CLONE_NEWNS));
        ASSIGN_OR_RETURN(
            struct stat ns,
            BackingFstatat(DirFd::kCwd, "/proc/thread-self/ns/mnt"));
        ASSIGN_OR_RETURN(std::string cwd, syscalls::getcwd());
        return Back{.root = std::move(root), .ns = ns.st_ino, .cwd = cwd};
      }).get();
  ASSERT_THAT(back, IsOk());
  EXPECT_EQ(back->ns, host.st_ino);
  EXPECT_EQ(back->cwd, "/");

  ASSERT_THAT(MountTmpfs(Covered()), IsOk());
  EXPECT_EQ(StatErrno(back->root, "covered/own"), 0);
  EXPECT_EQ(StatErrno(back->root, absl::StrCat("covered/", kOnTmpfs)), ENOENT);
  ASSERT_THAT(
      BackingOpenat(back->root, "made_after_return", O_CREAT | O_WRONLY, 0644),
      IsOk());
  EXPECT_EQ(StatErrno(DirFd::kCwd, absl::StrCat(Src(), "/made_after_return")),
            0);
}

// setns(2) into a mount namespace by a thread whose filesystem context
// (fs_struct) another thread shares is EINVAL (fs/namespace.c:mntns_install,
// fs->users, Linux v6.18): a std::async thread shares the process's.
TEST_F(CloneFactsTest, SetnsWithASharedFilesystemContextIsEinval) {
  absl::Status joined =
      std::async(std::launch::async, []() -> absl::Status {
        ASSIGN_OR_RETURN(
            FileDescriptor own,
            BackingOpenat(DirFd::kCwd, "/proc/thread-self/ns/mnt", O_RDONLY));
        return syscalls::setns(own, CLONE_NEWNS);
      }).get();
  EXPECT_EQ(StatusToErrno(joined), EINVAL);
}

// From a chroot, setns(2) into one's own new namespace (CloneSource does, so
// that "/" is a mount's root) moves root and working directory to that
// namespace's root (fs/namespace.c:mntns_install, set_fs_root, set_fs_pwd).
// A descriptor opened before the unshare, in the host's namespace, is then
// shown by /proc/<pid>/fd with its path from the host's global root
// (fs/d_path.c:__prepend_path's global-root branch: the walk never meets the
// reader's root, a copy), read through a /proc fd directory opened in the
// host's namespace before the unshare, as CloneSource does (d_path reads
// current->fs->root at the read); in the private copy that path names the
// same directory. Linux v6.18.
TEST_F(CloneFactsTest, SetnsIntoItsOwnNamespaceLeavesAChroot) {
  ASSERT_OK_AND_ASSIGN(struct stat real_root, BackingFstatat(DirFd::kCwd, "/"));
  ASSERT_OK_AND_ASSIGN(struct stat covered_stat,
                       BackingFstatat(DirFd::kCwd, Covered()));
  struct Seen {
    struct stat chrooted_root{};
    struct stat root{};
    std::string cwd;
    std::string path;
    struct stat at_path{};
  };
  absl::StatusOr<Seen> seen =
      std::async(std::launch::async, [&]() -> absl::StatusOr<Seen> {
        Seen s;
        ASSIGN_OR_RETURN(
            FileDescriptor covered,
            BackingOpenat(DirFd::kCwd, Covered(), O_PATH | O_DIRECTORY));
        std::string fd_path = ProcFdPath(covered);
        ASSIGN_OR_RETURN(FileDescriptor fds,
                         BackingOpenat(DirFd::kCwd, "/proc/thread-self/fd",
                                       O_PATH | O_DIRECTORY));
        RETURN_IF_ERROR(syscalls::unshare(CLONE_FS | CLONE_NEWNS));
        ASSIGN_OR_RETURN(
            FileDescriptor own,
            BackingOpenat(DirFd::kCwd, "/proc/thread-self/ns/mnt", O_RDONLY));
        RETURN_IF_ERROR(syscalls::chroot(base_));
        RETURN_IF_ERROR(syscalls::chdir("/"));
        ASSIGN_OR_RETURN(s.chrooted_root, BackingFstatat(DirFd::kCwd, "/"));
        RETURN_IF_ERROR(syscalls::setns(own, CLONE_NEWNS));
        ASSIGN_OR_RETURN(s.root, BackingFstatat(DirFd::kCwd, "/"));
        ASSIGN_OR_RETURN(s.cwd, syscalls::getcwd());
        std::array<char, PATH_MAX> link{};
        ASSIGN_OR_RETURN(
            size_t length,
            BackingReadlinkat(
                fds, std::string_view(fd_path).substr(fd_path.rfind('/') + 1),
                link.data(), link.size()));
        s.path.assign(link.data(), length);
        ASSIGN_OR_RETURN(s.at_path, BackingFstatat(DirFd::kCwd, s.path));
        return s;
      }).get();
  ASSERT_THAT(seen, IsOk());
  EXPECT_NE(seen->chrooted_root.st_ino, real_root.st_ino);
  EXPECT_EQ(seen->root.st_dev, real_root.st_dev);
  EXPECT_EQ(seen->root.st_ino, real_root.st_ino);
  EXPECT_EQ(seen->cwd, "/");
  EXPECT_EQ(seen->path, Covered());
  EXPECT_EQ(seen->at_path.st_dev, covered_stat.st_dev);
  EXPECT_EQ(seen->at_path.st_ino, covered_stat.st_ino);
}

// C5. umount(2) of SOURCE's own mount succeeds while only the clone is held:
// fs/namespace.c:do_umount asks fs/pnode.c:propagate_mount_busy about the
// references to that mount alone, and the clone is another mount. The clone
// goes on reading and writing the same filesystem.
TEST_F(CloneFactsTest, UmountOfTheSourceLeavesTheCloneServing) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor clone, CloneOf(Source()));
  ASSERT_THAT(MakePrivate(clone), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, OpenRoot(clone));

  ASSERT_THAT(BackingUmount2(Source(), 0), IsOk());
  source_mounted_ = false;

  EXPECT_EQ(StatErrno(root, "file"), 0);
  EXPECT_THAT(BackingOpenat(root, "made_after_umount",
                            O_CREAT | O_EXCL | O_WRONLY, 0644),
              IsOk());
  EXPECT_EQ(StatErrno(DirFd::kCwd, absl::StrCat(Src(), "/made_after_umount")),
            0);
}

// C5. A descriptor open on SOURCE's own mount (the one dcfs holds from its
// start) is a reference propagate_mount_busy counts: umount(2) is EBUSY while
// it is open, and succeeds once it is closed, the clone still held.
TEST_F(CloneFactsTest, ADescriptorOpenOnTheSourceKeepsItsUmountBusy) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor clone, CloneOf(Source()));
  ASSERT_THAT(MakePrivate(clone), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor held,
      BackingOpenat(DirFd::kCwd, Source(), O_RDONLY | O_DIRECTORY));

  EXPECT_EQ(StatusToErrno(BackingUmount2(Source(), 0)), EBUSY);

  ASSERT_THAT(syscalls::close(std::move(held)), IsOk());
  ASSERT_THAT(BackingUmount2(Source(), 0), IsOk());
  source_mounted_ = false;
}

// C6. rmdir, rename and unlink of a name the host has a mount on, made through
// the clone by a thread of the host's namespace, are EBUSY:
// fs/namei.c:vfs_rmdir, vfs_rename and vfs_unlink refuse a dentry that
// is_local_mountpoint finds, and fs/namespace.c:__is_local_mountpoint looks in
// the caller's namespace (current->nsproxy), not the clone's.
TEST_F(CloneFactsTest, AHostMountBlocksRmdirRenameAndUnlinkThroughTheClone) {
  ASSERT_THAT(Mkdir(absl::StrCat(Source(), "/empty")), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(Source(), "/other")), IsOk());
  ASSERT_THAT(MountTmpfs(absl::StrCat(Source(), "/empty")), IsOk());
  ASSERT_THAT(MountTmpfs(Covered()), IsOk());
  ASSERT_THAT(
      BackingMount(absl::StrCat(Source(), "/other").c_str(),
                   absl::StrCat(Source(), "/file"), nullptr, MS_BIND, nullptr),
      IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor clone, CloneOf(Source()));
  ASSERT_THAT(MakePrivate(clone), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, OpenRoot(clone));

  EXPECT_EQ(StatusToErrno(BackingUnlinkat(root, "empty", AT_REMOVEDIR)), EBUSY);
  EXPECT_EQ(StatusToErrno(BackingRenameat2(root, "covered", root, "moved", 0)),
            EBUSY);
  EXPECT_EQ(StatusToErrno(BackingUnlinkat(root, "file", 0)), EBUSY);
}

// C6 in dcfs's own namespace (Q1): __is_local_mountpoint looks in the caller's
// namespace, so a mount the host made before the namespace was made, which
// the namespace copied, blocks rmdir from it; one made after, which its
// private mounts did not get, does not. The rmdir then succeeds and
// fs/namei.c:vfs_rmdir detaches every mount on the removed directory
// (detach_mounts), the host's included.
TEST_F(CloneFactsTest, FromAPrivateNamespaceRmdirDetachesALaterHostMount) {
  std::string before = absl::StrCat(Source(), "/mounted_before");
  std::string after = absl::StrCat(Source(), "/mounted_after");
  ASSERT_THAT(Mkdir(before), IsOk());
  ASSERT_THAT(Mkdir(after), IsOk());
  ASSERT_THAT(MountTmpfs(before), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor ns, NewNamespace(/*make_private=*/true));
  ASSERT_OK_AND_ASSIGN(FileDescriptor clone,
                       InNamespace(ns, [&] { return CloneOf(Source()); }));
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, OpenRoot(clone));
  ASSERT_THAT(MountTmpfs(after), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t after_mount, MountId(DirFd::kCwd, after));

  EXPECT_EQ(StatusToErrno(InNamespace(
                ns,
                [&] {
                  return BackingUnlinkat(root, "mounted_before", AT_REMOVEDIR);
                })),
            EBUSY);
  EXPECT_THAT(
      InNamespace(
          ns,
          [&] { return BackingUnlinkat(root, "mounted_after", AT_REMOVEDIR); }),
      IsOk());

  EXPECT_EQ(StatErrno(DirFd::kCwd, after), ENOENT);
  ASSERT_OK_AND_ASSIGN(std::vector<uint64_t> listed, ListedMountIds());
  EXPECT_THAT(listed, Not(Contains(after_mount)));
}

// C7, Q2 (russ, 2026-12-15: accept and document). The clone takes the
// per-mount flags SOURCE's mount has when it is made (fs/namespace.c:clone_mnt
// copies mnt_flags), as statvfs(2) reports them (fs/statfs.c:flags_by_mnt).
TEST_F(CloneFactsTest, TheCloneHasTheSourcesMountFlagsAtCloneTime) {
  constexpr uint64_t kFlags =
      MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC | MS_NOATIME;
  ASSERT_THAT(BackingMount(nullptr, Source(), nullptr,
                           MS_REMOUNT | MS_BIND | kFlags, nullptr),
              IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor clone, CloneOf(Source()));
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, OpenRoot(clone));

  ASSERT_OK_AND_ASSIGN(struct statvfs vfs, BackingFstatvfs(root));
  constexpr uint64_t kStatFlags =
      ST_RDONLY | ST_NOSUID | ST_NODEV | ST_NOEXEC | ST_NOATIME;
  EXPECT_EQ(vfs.f_flag & kStatFlags, kStatFlags);
  EXPECT_EQ(StatusToErrno(BackingOpenat(root, "refused",
                                        O_CREAT | O_EXCL | O_WRONLY, 0644)
                              .status()),
            EROFS);
}

// statvfs(2)'s f_flag of the mount that `path` is on.
absl::StatusOr<uint64_t> MountFlagsOf(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, path, O_PATH | O_DIRECTORY));
  ASSIGN_OR_RETURN(struct statvfs vfs, BackingFstatvfs(fd));
  return vfs.f_flag;
}

// The per-mount flags that statvfs(2) tells apart beside those above
// (fs/statfs.c:flags_by_mnt): each set on SOURCE's mount alone shows there and
// on a clone made then, and not on the superblock's other mount.
TEST_F(CloneFactsTest, StatvfsShowsEachFlagOfAMountAndOfItsClone) {
  // sys/statvfs.h has no name for ST_NOSYMFOLLOW (include/linux/statfs.h).
  constexpr uint64_t kStNosymfollow = 0x2000;
  // The flags the cases set.
  constexpr uint64_t kTold =
      ST_NOATIME | ST_NODIRATIME | ST_RELATIME | kStNosymfollow;
  struct Case {
    uint64_t set;
    uint64_t shown;
  };
  for (Case c :
       {Case{.set = MS_RELATIME, .shown = ST_RELATIME},
        Case{.set = MS_STRICTATIME, .shown = 0},
        Case{.set = MS_STRICTATIME | MS_NODIRATIME, .shown = ST_NODIRATIME},
        Case{.set = MS_STRICTATIME | MS_NOSYMFOLLOW,
             .shown = kStNosymfollow}}) {
    SCOPED_TRACE(c.set);
    ASSERT_OK_AND_ASSIGN(uint64_t other, MountFlagsOf(Src()));
    ASSERT_THAT(BackingMount(nullptr, Source(), nullptr,
                             MS_REMOUNT | MS_BIND | c.set, nullptr),
                IsOk());
    ASSERT_OK_AND_ASSIGN(uint64_t source, MountFlagsOf(Source()));
    EXPECT_EQ(source & kTold, c.shown);
    ASSERT_OK_AND_ASSIGN(FileDescriptor clone, CloneOf(Source()));
    ASSERT_OK_AND_ASSIGN(FileDescriptor root, OpenRoot(clone));
    ASSERT_OK_AND_ASSIGN(struct statvfs cloned, BackingFstatvfs(root));
    EXPECT_EQ(cloned.f_flag, source);
    EXPECT_THAT(MountFlagsOf(Src()), IsOkAndHolds(other));
  }
}

// The path that readlink(2) of a /proc/self/fd link gives of an object on a
// detached clone is from the clone's root, whatever is mounted where
// (fs/d_path.c:prepend_path stops at the mount's root), and has " (deleted)"
// after it once the object has no name.
TEST_F(CloneFactsTest, ReadlinkOnACloneIsFromItsRootAndSaysDeleted) {
  ASSERT_THAT(WriteFile(absl::StrCat(Covered(), "/unlinked")), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor clone, CloneOf(Source()));
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, OpenRoot(clone));
  ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                       BackingOpenat(root, "covered/unlinked", O_PATH));
  auto link = [&file]() -> absl::StatusOr<std::string> {
    std::array<char, PATH_MAX> path{};
    ASSIGN_OR_RETURN(size_t length,
                     BackingReadlinkat(DirFd::kCwd, ProcFdPath(file),
                                       path.data(), path.size()));
    return std::string(path.data(), length);
  };
  EXPECT_THAT(link(), IsOkAndHolds("/covered/unlinked"));
  ASSERT_THAT(BackingUnlinkat(root, "covered/unlinked", 0), IsOk());
  EXPECT_THAT(link(), IsOkAndHolds("/covered/unlinked (deleted)"));
}

// A btrfs handle that names no object is ESTALE: on btrfs, one of a tree that
// does not exist, and on ext4 and xfs any, whose fh_to_dentry knows no such
// type (fs/libfs.c:generic_fh_to_dentry, fs/xfs/xfs_export.c:
// xfs_fs_fh_to_dentry; fs/fhandle.c makes the refusal ESTALE).
TEST_F(CloneFactsTest, ASubvolumesHandleOfNoSubvolumeIsStale) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor clone, CloneOf(Source()));
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, OpenRoot(clone));
  // chosen: a tree id that a new file system has not come to.
  constexpr uint64_t kNoTree = 1'000'000;
  EXPECT_EQ(StatusToErrno(SubvolumeRootHandle(kNoTree)
                              .OpenOn(root, O_RDONLY | O_DIRECTORY)
                              .status()),
            ESTALE);
}

// C7, Q2. A bind remount of SOURCE's mount after the clone is made changes
// that mount alone (fs/namespace.c:do_reconfigure_mnt sets its flags with
// set_mount_attributes): a read-only one refuses a write through SOURCE, and
// the clone still writes.
TEST_F(CloneFactsTest, ABindRemountOfTheSourceDoesNotReachTheClone) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor clone, CloneOf(Source()));
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, OpenRoot(clone));

  ASSERT_THAT(BackingMount(nullptr, Source(), nullptr,
                           MS_REMOUNT | MS_BIND | MS_RDONLY, nullptr),
              IsOk());

  EXPECT_EQ(
      StatusToErrno(BackingOpenat(DirFd::kCwd,
                                  absl::StrCat(Source(), "/through_source"),
                                  O_CREAT | O_EXCL | O_WRONLY, 0644)
                        .status()),
      EROFS);
  EXPECT_THAT(
      BackingOpenat(root, "through_clone", O_CREAT | O_EXCL | O_WRONLY, 0644),
      IsOk());
}

// C7, Q2. Nor does its rule for access times, also where the remount is of the
// filesystem itself: that sets the flags of the one mount it names, and of the
// superblock none of them (fs/namespace.c:do_remount, set_mount_attributes).
TEST_F(CloneFactsTest, ARemountsAccessTimeRuleDoesNotReachTheClone) {
  for (uint64_t bind : {uint64_t{0}, uint64_t{MS_BIND}}) {
    SCOPED_TRACE(bind);
    ASSERT_THAT(BackingMount(nullptr, Source(), nullptr,
                             MS_REMOUNT | MS_BIND | MS_STRICTATIME, nullptr),
                IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor clone, CloneOf(Source()));
    ASSERT_OK_AND_ASSIGN(FileDescriptor root, OpenRoot(clone));

    ASSERT_THAT(BackingMount(nullptr, Source(), nullptr,
                             MS_REMOUNT | bind | MS_NOATIME, nullptr),
                IsOk());

    ASSERT_OK_AND_ASSIGN(FileDescriptor source,
                         BackingOpenat(DirFd::kCwd, Source(), O_PATH));
    ASSERT_OK_AND_ASSIGN(absl::Time old, MakeAccessTimeOld(source, "covered"));
    ASSERT_THAT(ReadLinkOrList(source, "covered"), IsOk());
    EXPECT_THAT(AccessTime(source, "covered"), IsOkAndHolds(old));
    ASSERT_THAT(ReadLinkOrList(root, "covered"), IsOk());
    EXPECT_THAT(AccessTime(source, "covered"), IsOkAndHolds(Not(old)));
  }
}

// C7, Q2. A remount of the filesystem itself read-only reaches the clone: a
// write checks the superblock's read-only flag as well as the mount's
// (fs/namespace.c:__mnt_is_readonly, sb_rdonly). The superblock is vdb's, so
// the test makes it writable again before it ends.
TEST_F(CloneFactsTest, ASuperblockRemountReadOnlyReachesTheClone) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor clone, CloneOf(Source()));
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, OpenRoot(clone));

  ASSERT_THAT(
      BackingMount(nullptr, Source(), nullptr, MS_REMOUNT | MS_RDONLY, nullptr),
      IsOk());
  absl::Cleanup writable = [this] {
    EXPECT_THAT(BackingMount(nullptr, Source(), nullptr, MS_REMOUNT, nullptr),
                IsOk());
  };

  EXPECT_EQ(StatusToErrno(BackingOpenat(root, "refused",
                                        O_CREAT | O_EXCL | O_WRONLY, 0644)
                              .status()),
            EROFS);
}

// The clone can be made noatime before it is attached anywhere
// (fs/namespace.c:do_mount_setattr takes one of an anonymous namespace), and
// the flag is that mount's alone: a readlink and a listing through it move no
// access time, and through SOURCE's mount, a strictatime one, they do
// (fs/inode.c:atime_needs_update).
TEST_F(CloneFactsTest, ACloneMadeNoatimeAloneMovesNoAccessTime) {
  ASSERT_THAT(BackingMount(nullptr, Source(), nullptr,
                           MS_REMOUNT | MS_BIND | MS_STRICTATIME, nullptr),
              IsOk());
  ASSERT_THAT(BackingSymlinkat("target", DirFd::kCwd,
                               absl::StrCat(Source(), "/symlink")),
              IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor clone, CloneOf(Source()));
  ASSERT_THAT(syscalls::mount_setattr(clone, "", AT_EMPTY_PATH,
                                      {.attr_set = MOUNT_ATTR_NOATIME,
                                       .attr_clr = MOUNT_ATTR__ATIME,
                                       .propagation = 0,
                                       .userns_fd = 0}),
              IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor quiet, OpenRoot(clone));
  ASSERT_OK_AND_ASSIGN(FileDescriptor source,
                       BackingOpenat(DirFd::kCwd, Source(), O_PATH));
  for (std::string_view name : {"symlink", "covered"}) {
    SCOPED_TRACE(name);
    ASSERT_OK_AND_ASSIGN(absl::Time old, MakeAccessTimeOld(source, name));
    ASSERT_THAT(ReadLinkOrList(quiet, name), IsOk());
    EXPECT_THAT(AccessTime(source, name), IsOkAndHolds(old));
    ASSERT_THAT(ReadLinkOrList(source, name), IsOk());
    EXPECT_THAT(AccessTime(source, name), IsOkAndHolds(Not(old)));
  }
}

// An open by handle of a directory whose name the kernel has not cached looks
// for that name: it lists the parent (fs/exportfs/expfs.c:get_name) through the
// mount that the handle is opened on, by that mount's rule for access times. So
// the parent's moves under relatime if it is due, on every filesystem but
// btrfs, which has a search of its own (btrfs_get_name); a file's handle asks
// for no name. Through a noatime clone it moves none, and the name is cached
// then: the same open through the other mount after it moves none either.
TEST_F(CloneFactsTest, AnOpenByHandleOfADirectoryMayListItsParent) {
  ASSERT_THAT(BackingMount(nullptr, Source(), nullptr,
                           MS_REMOUNT | MS_BIND | MS_RELATIME, nullptr),
              IsOk());
  ASSERT_THAT(Mkdir(absl::StrCat(Covered(), "/below")), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor clone, CloneOf(Source()));
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, OpenRoot(clone));
  ASSERT_OK_AND_ASSIGN(FileDescriptor quiet_clone, CloneOf(Source()));
  ASSERT_THAT(syscalls::mount_setattr(quiet_clone, "", AT_EMPTY_PATH,
                                      {.attr_set = MOUNT_ATTR_NOATIME,
                                       .attr_clr = MOUNT_ATTR__ATIME,
                                       .propagation = 0,
                                       .userns_fd = 0}),
              IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor quiet, OpenRoot(quiet_clone));
  ASSERT_OK_AND_ASSIGN(FileHandle directory,
                       FileHandle::FromDirEntry(root, "covered/below"));
  ASSERT_OK_AND_ASSIGN(FileHandle file,
                       FileHandle::FromDirEntry(root, "covered/own"));
  ASSERT_OK_AND_ASSIGN(absl::Time old, MakeAccessTimeOld(root, "covered"));

  // Twice each time (DropCachesQuiesced): one drop keeps the names just used.
  // That it forgets them, the last open shows.
  ASSERT_THAT(DropCachesQuiesced(Src()), IsOk());
  ASSERT_THAT(file.OpenOn(root, O_RDONLY), IsOk());
  EXPECT_THAT(AccessTime(root, "covered"), IsOkAndHolds(old)) << "a file";

  ASSERT_THAT(DropCachesQuiesced(Src()), IsOk());
  ASSERT_THAT(directory.OpenOn(quiet, O_PATH), IsOk());
  EXPECT_THAT(AccessTime(root, "covered"), IsOkAndHolds(old)) << "noatime";
  ASSERT_THAT(directory.OpenOn(root, O_RDONLY | O_DIRECTORY), IsOk());
  EXPECT_THAT(AccessTime(root, "covered"), IsOkAndHolds(old)) << "connected";

  ASSERT_THAT(DropCachesQuiesced(Src()), IsOk());
  ASSERT_THAT(directory.OpenOn(root, O_RDONLY | O_DIRECTORY), IsOk());
  ASSERT_OK_AND_ASSIGN(struct statfs fs, BackingFstatfs(root));
  if (static_cast<uint32_t>(fs.f_type) == BTRFS_SUPER_MAGIC) {
    EXPECT_THAT(AccessTime(root, "covered"), IsOkAndHolds(old));
  } else {
    EXPECT_THAT(AccessTime(root, "covered"), IsOkAndHolds(Not(old)));
  }
}

// C8. A file made through the clone in a directory the host has a mount on is
// made in that directory, on SOURCE's filesystem (the clone has no mount
// there, C1): the host does not see it at that path while its mount is
// there, and sees it once the mount is gone.
TEST_F(CloneFactsTest, AFileMadeThroughTheCloneLandsInTheCoveredDirectory) {
  ASSERT_THAT(MountTmpfs(Covered()), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor clone, CloneOf(Source()));
  ASSERT_THAT(MakePrivate(clone), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, OpenRoot(clone));

  ASSERT_THAT(BackingOpenat(root, "covered/made_in_clone",
                            O_CREAT | O_EXCL | O_WRONLY, 0644),
              IsOk());

  std::string in_host = absl::StrCat(Covered(), "/made_in_clone");
  EXPECT_EQ(StatErrno(DirFd::kCwd, in_host), ENOENT);
  ASSERT_THAT(BackingUmount2(Covered(), 0), IsOk());
  EXPECT_EQ(StatErrno(DirFd::kCwd, in_host), 0);
}

}  // namespace
}  // namespace dcfs
