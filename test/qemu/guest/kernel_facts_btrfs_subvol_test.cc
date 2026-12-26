// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What btrfs subvolumes look like through a clone of SOURCE, pinned: the
// facts dcfs's derived identity of a subvolume rests on (nodeid 2^63 + tree
// id, a generation from the uuid, the decode's own "below SOURCE" check;
// docs/plan/notes/clone-of-source-plan-2026-12-15.md, section 2, B1-B9).
// Each test fails when its fact stops being true.
//
// SOURCE is a directory of the test's btrfs (vdb), not its top, so that a
// subvolume can lie outside it (B5). It is read through a clone made as dcfs
// will make it (test/qemu/guest/source_clone.h:CloneInPrivateNamespace);
// subvolumes are made and deleted in the host, through the directory's own
// path. Subvolumes are not mounts, so the clone shows them all.
//
// Kernel citations are path:symbol in Linux v6.18, the guest's kernel. Nothing
// here waits for anything: each fact follows from syscalls that have returned.

#include <asm-generic/errno.h>
// include-cleaner attributes the CLOCK_ ids to this header, not <ctime>.
#include <bits/time.h>
#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/btrfs_tree.h>
#include <linux/stat.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>

#include <algorithm>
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

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/ioctl_named_requests.h"  // IWYU pragma: keep
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/btrfs_root_item.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/source_clone.h"
#include "test/qemu/guest/timestamps.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Each;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::Field;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::Pair;
using ::testing::UnorderedElementsAre;

using SubvolInfo = struct btrfs_ioctl_get_subvol_info_args;

// The handle's size is at most MAX_HANDLE_SZ (name_to_handle_at(2)).
constexpr size_t kMaxHandleBytes = 128;
// include/linux/exportfs.h:fid_type, which is not UAPI: a btrfs handle of
// objectid, root objectid and generation, 20 bytes
// (fs/btrfs/export.c:BTRFS_FID_SIZE_NON_CONNECTABLE, in 32-bit words).
constexpr int kFileidBtrfsWithoutParent = 0x4d;
constexpr uint32_t kBtrfsFidBytes = 20;
// Where fs/btrfs/export.h:struct btrfs_fid (packed) keeps its fields.
constexpr size_t kFidObjectid = 0;
constexpr size_t kFidRootObjectid = 8;
constexpr size_t kFidGeneration = 16;
// chosen: the kernel's default overflow uid and gid
// (/proc/sys/kernel/overflowuid), which own nothing here.
constexpr uid_t kNobody = 65534;

// A file handle of at most kMaxHandleBytes bytes.
class Handle {
 public:
  Handle() { get().handle_bytes = kMaxHandleBytes; }

  // A btrfs handle with no parent, built from its fields: what dcfs will
  // build from a subvolume nodeid (objectid 256, generation 0).
  static Handle Btrfs(uint64_t objectid, uint64_t root, uint32_t generation) {
    Handle handle;
    handle.get().handle_bytes = kBtrfsFidBytes;
    handle.get().handle_type = kFileidBtrfsWithoutParent;
    handle.Put(kFidObjectid, objectid);
    handle.Put(kFidRootObjectid, root);
    handle.Put(kFidGeneration, generation);
    return handle;
  }

  file_handle &get() {
    return *reinterpret_cast<file_handle *>(&buffer_.front());
  }
  const file_handle &get() const {
    return *reinterpret_cast<const file_handle *>(&buffer_.front());
  }
  uint64_t objectid() const { return At<uint64_t>(kFidObjectid); }
  uint64_t root() const { return At<uint64_t>(kFidRootObjectid); }
  uint32_t generation() const { return At<uint32_t>(kFidGeneration); }

 private:
  static constexpr size_t kBytesAt = offsetof(file_handle, f_handle);

  template <typename T>
  T At(size_t offset) const {
    std::array<unsigned char, sizeof(T)> bytes = {};
    std::ranges::copy(std::span(buffer_).subspan(kBytesAt + offset, sizeof(T)),
                      bytes.begin());
    return std::bit_cast<T>(bytes);
  }
  template <typename T>
  void Put(size_t offset, T value) {
    auto bytes = std::bit_cast<std::array<unsigned char, sizeof(T)>>(value);
    absl::c_copy(bytes, std::span(buffer_).subspan(kBytesAt + offset).begin());
  }

  alignas(file_handle)
      std::array<unsigned char, sizeof(file_handle) + kMaxHandleBytes> buffer_ =
          {};
};

// The handle of `path` under `dir` (name_to_handle_at(2), flags 0).
absl::StatusOr<Handle> HandleOf(DirFd dir, std::string_view path) {
  Handle handle;
  int mount_id = 0;
  RETURN_IF_ERROR(BackingNameToHandleAt(dir, path, handle.get(), mount_id));
  return handle;
}

// The errno of open_by_handle_at(2) of `handle` on `mount`, 0 when it opens.
int OpenErrno(const FileDescriptor &mount, const Handle &handle) {
  return StatusToErrno(
      BackingOpenByHandleAt(mount, handle.get(), O_RDONLY).status());
}

// The errno of fstatat(2) of `path` under `dir`, 0 when it is there.
int StatErrno(DirFd dir, std::string_view path) {
  return StatusToErrno(BackingFstatat(dir, path, AT_SYMLINK_NOFOLLOW).status());
}

absl::StatusOr<struct stat> StatAt(DirFd dir, std::string_view path) {
  return BackingFstatat(dir, path, AT_SYMLINK_NOFOLLOW);
}

// Where an inode is: its st_dev and st_ino.
using Place = std::pair<dev_t, ino_t>;

Place PlaceOf(const struct stat &st) { return {st.st_dev, st.st_ino}; }

// The place of the directory `dir`, then of each of `steps` directories
// above it, each reached by openat(2) of ".." from the one before.
absl::StatusOr<std::vector<Place>> UpFrom(const FileDescriptor &dir,
                                          int steps) {
  ASSIGN_OR_RETURN(struct stat of_dir, BackingFstat(dir));
  std::vector<Place> places = {PlaceOf(of_dir)};
  FileDescriptor at;
  for (int step = 0; step < steps; ++step) {
    ASSIGN_OR_RETURN(
        at, BackingOpenat(step == 0 ? dir : at, "..", O_RDONLY | O_DIRECTORY));
    ASSIGN_OR_RETURN(struct stat of_at, BackingFstat(at));
    places.push_back(PlaceOf(of_at));
  }
  return places;
}

// BTRFS_IOC_GET_SUBVOL_INFO on `fd`: the subvolume the inode is in
// (fs/btrfs/ioctl.c:btrfs_ioctl_get_subvol_info).
absl::StatusOr<SubvolInfo> InfoOf(const FileDescriptor &fd) {
  SubvolInfo info = {};
  RETURN_IF_ERROR(BackingIoctl<BTRFS_IOC_GET_SUBVOL_INFO>(fd, &info).status());
  return info;
}

absl::StatusOr<SubvolInfo> InfoAt(DirFd dir, std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd, BackingOpenat(dir, path, O_RDONLY));
  return InfoOf(fd);
}

std::array<uint8_t, BTRFS_UUID_SIZE> Uuid(
    const uint8_t (&uuid)[BTRFS_UUID_SIZE]) {
  return std::to_array(uuid);
}

// The tree id statx(2) reports for `path` under `dir`: STATX_SUBVOL, set by
// fs/btrfs/inode.c:btrfs_getattr to the tree the inode is in.
absl::StatusOr<uint64_t> SubvolOf(DirFd dir, std::string_view path) {
  ASSIGN_OR_RETURN(struct statx stx,
                   BackingStatx(dir, path, AT_SYMLINK_NOFOLLOW, STATX_SUBVOL));
  if ((stx.stx_mask & STATX_SUBVOL) == 0) {
    return absl::InternalError("statx gave no subvolume");
  }
  return stx.stx_subvol;
}

// Adds the name and inode of each record of `records` (what getdents64(2)
// wrote), except "." and "..": an error if a record is cut short or its
// length is wrong.
absl::Status AddInos(std::span<const char> records,
                     absl::flat_hash_map<std::string, uint64_t> &inos) {
  constexpr size_t kInoAt = offsetof(syscalls::linux_dirent64, d_ino);
  constexpr size_t kReclenAt = offsetof(syscalls::linux_dirent64, d_reclen);
  constexpr size_t kNameAt = offsetof(syscalls::linux_dirent64, d_name);
  while (!records.empty()) {
    size_t reclen = records.size() > kNameAt
                        ? Load<uint16_t>(records.subspan(kReclenAt))
                        : 0;
    if (reclen <= kNameAt || reclen > records.size()) {
      return absl::InternalError("a getdents64 record of a wrong length");
    }
    std::span<const char> field = records.subspan(kNameAt, reclen - kNameAt);
    std::string_view name(field.begin(), std::ranges::find(field, '\0'));
    if (name != "." && name != "..") {
      inos[name] = Load<uint64_t>(records.subspan(kInoAt));
    }
    records = records.subspan(reclen);
  }
  return absl::OkStatus();
}

// Each name in the directory `path` under `dir` (without "." and "..") with
// the d_ino getdents64(2) gives it.
absl::StatusOr<absl::flat_hash_map<std::string, uint64_t>> DirentInos(
    DirFd dir, std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(dir, path, O_RDONLY | O_DIRECTORY));
  absl::flat_hash_map<std::string, uint64_t> inos;
  // chosen: room for every entry these tests make in one call; the loop
  // reads to the end, so any size gives the same map.
  constexpr size_t kBufferBytes = 4096;
  std::vector<char> buf(kBufferBytes);
  while (true) {
    ASSIGN_OR_RETURN(ssize_t n, BackingGetdents64(fd, buf.data(), buf.size()));
    if (n == 0) return inos;
    RETURN_IF_ERROR(AddInos(
        std::span<const char>(buf).first(static_cast<size_t>(n)), inos));
  }
}

// The "major:minor" mountinfo gives mount `id` in the calling thread's
// namespace: the superblock's s_dev (fs/proc_namespace.c:show_mountinfo).
absl::StatusOr<std::string> MountinfoDevice(uint64_t id) {
  ASSIGN_OR_RETURN(std::string text,
                   ReadFileToString("/proc/thread-self/mountinfo"));
  std::string prefix = absl::StrCat(id, " ");
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    if (!absl::StartsWith(line, prefix)) continue;
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    // chosen: the third field (mount id, parent id, major:minor).
    constexpr size_t kDeviceField = 2;
    return std::string(fields.at(kDeviceField));
  }
  return absl::NotFoundError(absl::StrCat("no mount ", id, " in mountinfo"));
}

std::string DeviceName(dev_t dev) {
  return absl::StrCat(major(dev), ":", minor(dev));
}

// Copies `name` into an ioctl's fixed name field, keeping its last byte the
// NUL that ends it (the names here are a few bytes long).
template <typename Args>
void SetName(Args &args, std::string_view name) {
  name.copy(args.name, sizeof(args.name) - 1);
}

absl::StatusOr<FileDescriptor> OpenDirectory(std::string_view path) {
  return BackingOpenat(DirFd::kCwd, path, O_RDONLY | O_DIRECTORY);
}

// The subvolumes a test made in the host, which it deletes again in TearDown,
// the last made first, so that a nested one goes before its parent.
class MadeSubvolumes {
 public:
  // An empty subvolume `name` in the directory `dir`
  // (fs/btrfs/ioctl.c:btrfs_ioctl_snap_create, create_subvol).
  absl::Status Create(std::string_view dir, std::string_view name) {
    struct btrfs_ioctl_vol_args args = {};
    SetName(args, name);
    ASSIGN_OR_RETURN(FileDescriptor at, OpenDirectory(dir));
    RETURN_IF_ERROR(BackingIoctl<BTRFS_IOC_SUBVOL_CREATE>(at, &args).status());
    made_.emplace_back(dir, name);
    return absl::OkStatus();
  }

  // A writable snapshot `name` in `dir` of the subvolume at `source`
  // (fs/btrfs/ioctl.c:btrfs_ioctl_snap_create_v2).
  absl::Status Snapshot(std::string_view source, std::string_view dir,
                        std::string_view name) {
    struct btrfs_ioctl_vol_args_v2 args = {};
    SetName(args, name);
    ASSIGN_OR_RETURN(FileDescriptor from, OpenDirectory(source));
    ASSIGN_OR_RETURN(FileDescriptor at, OpenDirectory(dir));
    RETURN_IF_ERROR(BackingIoctl<BTRFS_IOC_SNAP_CREATE_V2>(
                        at, {.args = args, .named = from})
                        .status());
    made_.emplace_back(dir, name);
    return absl::OkStatus();
  }

  // Deletes the subvolume `name` in `dir` (BTRFS_IOC_SNAP_DESTROY,
  // fs/btrfs/ioctl.c:btrfs_ioctl_snap_destroy), and forgets it.
  absl::Status Delete(std::string_view dir, std::string_view name) {
    RETURN_IF_ERROR(Destroy(dir, name));
    Forget(dir, name);
    return absl::OkStatus();
  }

  // Forgets `name` in `dir`, which the test deleted some other way.
  void Forget(std::string_view dir, std::string_view name) {
    std::erase(made_, std::pair<std::string, std::string>(dir, name));
  }

  void DeleteAll() {
    while (!made_.empty()) {
      auto [dir, name] = std::move(made_.back());
      made_.pop_back();
      EXPECT_THAT(Destroy(dir, name), IsOk()) << dir << "/" << name;
    }
  }

 private:
  static absl::Status Destroy(std::string_view dir, std::string_view name) {
    struct btrfs_ioctl_vol_args args = {};
    SetName(args, name);
    ASSIGN_OR_RETURN(FileDescriptor at, OpenDirectory(dir));
    return BackingIoctl<BTRFS_IOC_SNAP_DESTROY>(at, &args).status();
  }

  std::vector<std::pair<std::string, std::string>> made_;
};

class SubvolFactsTest : public ::testing::Test {
 protected:
  // The test's directory on vdb holds src/, SOURCE, read through `root_`.
  void SetUp() override {
    base_ = absl::StrCat(
        TestTmp(), "/",
        ::testing::UnitTest::GetInstance()->current_test_info()->name());
    ASSERT_THAT(Mkdir(base_), IsOk());
    ASSERT_THAT(Mkdir(Src()), IsOk());
    ASSERT_OK_AND_ASSIGN(clone_, CloneInPrivateNamespace(Src()));
    ASSERT_OK_AND_ASSIGN(root_, OpenRoot(clone_));
  }

  // No mount is made below base_, so RemoveAll removes only directories.
  void TearDown() override {
    subvolumes_.DeleteAll();
    RemoveAll(base_);
  }

  std::string Src() const { return absl::StrCat(base_, "/src"); }
  std::string InSrc(std::string_view path) const {
    return absl::StrCat(Src(), "/", path);
  }

  // In SOURCE: the subvolume `a` holding a file and the subvolume `b`, and
  // `snap`, a snapshot of `a`.
  absl::Status MakeSnapshotOfANest() {
    RETURN_IF_ERROR(subvolumes_.Create(Src(), "a"));
    RETURN_IF_ERROR(subvolumes_.Create(InSrc("a"), "b"));
    RETURN_IF_ERROR(WriteFile(InSrc("a/file")));
    return subvolumes_.Snapshot(InSrc("a"), Src(), "snap");
  }

  std::string base_;
  FileDescriptor clone_;
  FileDescriptor root_;
  MadeSubvolumes subvolumes_;
};

// B1. A subvolume's root is inode BTRFS_FIRST_FREE_OBJECTID (256) of its own
// tree, and fs/btrfs/inode.c:btrfs_getattr gives it that tree's anonymous
// device (root->anon_dev) as st_dev; its mount is the parent's, as a
// subvolume is no mount. A plain directory beside it has its parent's device.
TEST_F(SubvolFactsTest, ASubvolumeRootIsInode256OnADeviceOfItsOwn) {
  ASSERT_THAT(subvolumes_.Create(Src(), "sv"), IsOk());
  ASSERT_THAT(Mkdir(InSrc("plain")), IsOk());

  ASSERT_OK_AND_ASSIGN(struct stat of_root, BackingFstat(root_));
  ASSERT_OK_AND_ASSIGN(struct stat of_sv, StatAt(root_, "sv"));
  ASSERT_OK_AND_ASSIGN(struct stat of_plain, StatAt(root_, "plain"));
  EXPECT_TRUE(S_ISDIR(of_sv.st_mode));
  EXPECT_EQ(of_sv.st_ino, BTRFS_FIRST_FREE_OBJECTID);
  EXPECT_NE(of_sv.st_dev, of_root.st_dev);
  EXPECT_EQ(of_plain.st_dev, of_root.st_dev);
  ASSERT_OK_AND_ASSIGN(uint64_t root_mount, MountId(root_, ""));
  EXPECT_THAT(MountId(root_, "sv"), IsOkAndHolds(root_mount));
}

// B2. The parent's getdents64 gives a subvolume's entry the tree id as d_ino,
// not 256: fs/btrfs/inode.c:btrfs_real_readdir reports the dir item's
// location.objectid, which for a subvolume is its ROOT_ITEM key. A plain
// directory's d_ino is its st_ino.
TEST_F(SubvolFactsTest, TheParentListsASubvolumeWithItsTreeIdAsDIno) {
  ASSERT_THAT(subvolumes_.Create(Src(), "sv"), IsOk());
  ASSERT_THAT(Mkdir(InSrc("plain")), IsOk());
  ASSERT_OK_AND_ASSIGN(SubvolInfo info, InfoAt(root_, "sv"));
  ASSERT_OK_AND_ASSIGN(struct stat of_plain, StatAt(root_, "plain"));

  EXPECT_THAT(DirentInos(root_, "."),
              IsOkAndHolds(UnorderedElementsAre(
                  Pair("sv", info.treeid), Pair("plain", of_plain.st_ino))));
  EXPECT_NE(info.treeid, BTRFS_FIRST_FREE_OBJECTID);
}

// B3. BTRFS_IOC_GET_SUBVOL_INFO through the clone, on the subvolume's root or
// any inode in it, answers from its root item and ROOT_BACKREF
// (fs/btrfs/ioctl.c:btrfs_ioctl_get_subvol_info): the tree id statx gives as
// stx_subvol, a nonzero uuid (create_subvol: generate_random_guid), no parent
// uuid for a subvolume that is no snapshot, its otransid, and the tree,
// directory and name it is linked at.
TEST_F(SubvolFactsTest, GetSubvolInfoNamesTheTreeUuidAndWhereItIsLinked) {
  ASSERT_THAT(subvolumes_.Create(Src(), "sv"), IsOk());
  ASSERT_THAT(WriteFile(InSrc("sv/file")), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat of_root, BackingFstat(root_));
  ASSERT_OK_AND_ASSIGN(uint64_t src_tree, SubvolOf(root_, "."));

  ASSERT_OK_AND_ASSIGN(SubvolInfo info, InfoAt(root_, "sv"));
  EXPECT_THAT(SubvolOf(root_, "sv"), IsOkAndHolds(info.treeid));
  EXPECT_THAT(SubvolOf(root_, "sv/file"), IsOkAndHolds(info.treeid));
  EXPECT_THAT(Uuid(info.uuid), Not(Each(0)));
  EXPECT_THAT(Uuid(info.parent_uuid), Each(0));
  EXPECT_NE(info.otransid, uint64_t{0});
  EXPECT_EQ(info.parent_id, src_tree);
  EXPECT_EQ(info.dirid, of_root.st_ino);
  EXPECT_EQ(std::string_view(info.name), "sv");
  ASSERT_OK_AND_ASSIGN(SubvolInfo of_file, InfoAt(root_, "sv/file"));
  EXPECT_EQ(of_file.treeid, info.treeid);
  EXPECT_EQ(Uuid(of_file.uuid), Uuid(info.uuid));
}

// B3. GET_SUBVOL_INFO's `generation` is the root item's
// (btrfs_root_generation), which a commit that changes the tree moves on
// (fs/btrfs/transaction.c:commit_fs_roots calls
// fs/btrfs/root-tree.c:btrfs_set_root_node): no identity can rest on it. The
// uuid and otransid stay.
TEST_F(SubvolFactsTest, GetSubvolInfosGenerationMovesButUuidAndOtransidStay) {
  ASSERT_THAT(subvolumes_.Create(Src(), "sv"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor sv,
                       BackingOpenat(root_, "sv", O_RDONLY | O_DIRECTORY));
  ASSERT_THAT(BackingSyncfs(sv), IsOk());
  ASSERT_OK_AND_ASSIGN(SubvolInfo before, InfoOf(sv));

  ASSERT_THAT(BackingOpenat(sv, "file", O_CREAT | O_EXCL | O_WRONLY, 0644),
              IsOk());
  ASSERT_THAT(BackingSyncfs(sv), IsOk());

  ASSERT_OK_AND_ASSIGN(SubvolInfo after, InfoOf(sv));
  EXPECT_GT(after.generation, before.generation);
  EXPECT_EQ(Uuid(after.uuid), Uuid(before.uuid));
  EXPECT_EQ(after.otransid, before.otransid);
  EXPECT_EQ(after.treeid, before.treeid);
}

// B3. GET_SUBVOL_INFO checks no capability and no owner
// (fs/btrfs/ioctl.c:btrfs_ioctl dispatches it with no capable() call): on a
// descriptor opened through the clone, a thread with no effective capability
// at the overflow fsuid gets root's answer. The same thread's
// BTRFS_IOC_TREE_SEARCH, which needs CAP_SYS_ADMIN (btrfs_ioctl_tree_search),
// is EPERM: the drop took.
TEST_F(SubvolFactsTest, GetSubvolInfoNeedsNoPrivilege) {
  ASSERT_THAT(subvolumes_.Create(Src(), "sv"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor sv,
                       BackingOpenat(root_, "sv", O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(SubvolInfo as_root, InfoOf(sv));

  absl::StatusOr<std::pair<SubvolInfo, int>> unprivileged =
      std::async(
          std::launch::async,
          [&]() -> absl::StatusOr<std::pair<SubvolInfo, int>> {
            RETURN_IF_ERROR(syscalls::setfsgid(kNobody));
            RETURN_IF_ERROR(syscalls::setfsuid(kNobody));
            ASSIGN_OR_RETURN(syscalls::CapabilitySets sets, syscalls::capget());
            sets.effective = {};
            RETURN_IF_ERROR(syscalls::capset(sets));
            ASSIGN_OR_RETURN(SubvolInfo info, InfoOf(sv));
            struct btrfs_ioctl_search_args search = {};
            int search_errno = StatusToErrno(
                BackingIoctl<BTRFS_IOC_TREE_SEARCH>(sv, &search).status());
            return std::pair(info, search_errno);
          })
          .get();

  ASSERT_THAT(unprivileged, IsOk());
  EXPECT_EQ(unprivileged->first.treeid, as_root.treeid);
  EXPECT_EQ(Uuid(unprivileged->first.uuid), Uuid(as_root.uuid));
  EXPECT_EQ(unprivileged->second, EPERM);
}

// B4. name_to_handle_at(2) of a subvolume root gives a btrfs handle with no
// parent: objectid 256, the tree id as root objectid, and the root inode's
// generation (fs/btrfs/export.c:btrfs_encode_fh). It opens on the clone's
// mount, and so does one built from the tree id alone with generation 0,
// which fs/btrfs/export.c:btrfs_get_dentry does not check. A wrong nonzero
// generation, an objectid below 256 or a tree that does not exist is ESTALE
// (fs/fhandle.c:do_handle_to_path turns every decode error but ENOMEM into it).
TEST_F(SubvolFactsTest, ASubvolumeRootsHandleIsInode256OfItsTree) {
  ASSERT_THAT(subvolumes_.Create(Src(), "sv"), IsOk());
  ASSERT_OK_AND_ASSIGN(SubvolInfo info, InfoAt(root_, "sv"));
  ASSERT_OK_AND_ASSIGN(struct stat of_sv, StatAt(root_, "sv"));

  ASSERT_OK_AND_ASSIGN(Handle taken, HandleOf(root_, "sv"));
  EXPECT_EQ(taken.get().handle_type, kFileidBtrfsWithoutParent);
  EXPECT_EQ(taken.get().handle_bytes, kBtrfsFidBytes);
  EXPECT_EQ(taken.objectid(), BTRFS_FIRST_FREE_OBJECTID);
  EXPECT_EQ(taken.root(), info.treeid);
  EXPECT_NE(taken.generation(), uint32_t{0});

  for (const Handle &handle :
       {taken, Handle::Btrfs(BTRFS_FIRST_FREE_OBJECTID, info.treeid, 0)}) {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor opened,
        BackingOpenByHandleAt(root_, handle.get(), O_RDONLY | O_DIRECTORY));
    ASSERT_OK_AND_ASSIGN(struct stat of_opened, BackingFstat(opened));
    EXPECT_EQ(of_opened.st_dev, of_sv.st_dev);
    EXPECT_EQ(of_opened.st_ino, of_sv.st_ino);
  }
  EXPECT_EQ(
      OpenErrno(root_, Handle::Btrfs(BTRFS_FIRST_FREE_OBJECTID, info.treeid,
                                     taken.generation() + 1)),
      ESTALE);
  EXPECT_EQ(OpenErrno(root_, Handle::Btrfs(BTRFS_EMPTY_SUBVOL_DIR_OBJECTID,
                                           info.treeid, 0)),
            ESTALE);
  // The next tree id, which no subvolume has yet (B6).
  EXPECT_EQ(OpenErrno(root_, Handle::Btrfs(BTRFS_FIRST_FREE_OBJECTID,
                                           info.treeid + 1, 0)),
            ESTALE);
}

// B4. A file's handle in a subvolume names its inode and the subvolume's
// tree (btrfs_encode_fh), and opens through the clone's mount.
TEST_F(SubvolFactsTest, AFilesHandleInASubvolumeOpensThroughTheClone) {
  ASSERT_THAT(subvolumes_.Create(Src(), "sv"), IsOk());
  ASSERT_THAT(WriteFile(InSrc("sv/file")), IsOk());
  ASSERT_OK_AND_ASSIGN(SubvolInfo info, InfoAt(root_, "sv"));
  ASSERT_OK_AND_ASSIGN(struct stat of_file, StatAt(root_, "sv/file"));

  ASSERT_OK_AND_ASSIGN(Handle handle, HandleOf(root_, "sv/file"));
  EXPECT_EQ(handle.get().handle_type, kFileidBtrfsWithoutParent);
  EXPECT_EQ(handle.objectid(), of_file.st_ino);
  EXPECT_EQ(handle.root(), info.treeid);
  ASSERT_OK_AND_ASSIGN(FileDescriptor opened,
                       BackingOpenByHandleAt(root_, handle.get(), O_RDONLY));
  ASSERT_OK_AND_ASSIGN(struct stat of_opened, BackingFstat(opened));
  EXPECT_EQ(of_opened.st_dev, of_file.st_dev);
  EXPECT_EQ(of_opened.st_ino, of_file.st_ino);
}

// B5. A handle of a subvolume outside the clone's root opens as root on the
// clone's mount: with CAP_DAC_READ_SEARCH, fs/fhandle.c:may_decode_fh sets no
// HANDLE_CHECK_SUBTREE, so vfs_dentry_acceptable takes any dentry. Its ".." is
// ENOENT: fs/namei.c:follow_dotdot refuses a parent that path_connected finds
// outside the mount's root. Inside, ".." walks up to the clone's root, whose
// ".." is itself (the clone has no parent mount). dcfs must make the check.
TEST_F(SubvolFactsTest, ASubvolumeOutsideTheCloneOpensByHandleButHasNoParent) {
  ASSERT_THAT(subvolumes_.Create(base_, "out"), IsOk());
  ASSERT_THAT(subvolumes_.Create(Src(), "sv"), IsOk());
  std::string out = absl::StrCat(base_, "/out");
  ASSERT_OK_AND_ASSIGN(struct stat of_out, StatAt(DirFd::kCwd, out));
  ASSERT_OK_AND_ASSIGN(SubvolInfo out_info, InfoAt(DirFd::kCwd, out));
  ASSERT_OK_AND_ASSIGN(SubvolInfo sv_info, InfoAt(root_, "sv"));
  ASSERT_OK_AND_ASSIGN(struct stat of_root, BackingFstat(root_));

  ASSERT_OK_AND_ASSIGN(
      FileDescriptor opened_out,
      BackingOpenByHandleAt(
          root_,
          Handle::Btrfs(BTRFS_FIRST_FREE_OBJECTID, out_info.treeid, 0).get(),
          O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(struct stat of_opened_out, BackingFstat(opened_out));
  EXPECT_EQ(of_opened_out.st_dev, of_out.st_dev);
  EXPECT_EQ(of_opened_out.st_ino, of_out.st_ino);
  EXPECT_EQ(StatErrno(opened_out, ".."), ENOENT);

  ASSERT_OK_AND_ASSIGN(
      FileDescriptor opened_sv,
      BackingOpenByHandleAt(
          root_,
          Handle::Btrfs(BTRFS_FIRST_FREE_OBJECTID, sv_info.treeid, 0).get(),
          O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(struct stat of_sv_parent, StatAt(opened_sv, ".."));
  EXPECT_EQ(of_sv_parent.st_dev, of_root.st_dev);
  EXPECT_EQ(of_sv_parent.st_ino, of_root.st_ino);
  ASSERT_OK_AND_ASSIGN(struct stat of_root_parent, StatAt(root_, ".."));
  EXPECT_EQ(of_root_parent.st_dev, of_root.st_dev);
  EXPECT_EQ(of_root_parent.st_ino, of_root.st_ino);
}

// B4 and B5 with no dentry cached, as after a restart: drop_caches drops the
// unused dentries (fs/drop_caches.c:drop_caches_sysctl_handler), so each
// decode builds its dentry and fs/exportfs/expfs.c:exportfs_decode_fh_raw
// reconnects a directory (reconnect_path) on the clone's mount, whose root
// is not the superblock's. The answers are the warm ones.
TEST_F(SubvolFactsTest, HandlesDecodeTheSameWithNoDentryCached) {
  ASSERT_THAT(subvolumes_.Create(base_, "out"), IsOk());
  ASSERT_THAT(subvolumes_.Create(Src(), "sv"), IsOk());
  ASSERT_THAT(WriteFile(InSrc("sv/file")), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat of_root, BackingFstat(root_));
  ASSERT_OK_AND_ASSIGN(struct stat of_sv, StatAt(root_, "sv"));
  ASSERT_OK_AND_ASSIGN(struct stat of_file, StatAt(root_, "sv/file"));
  std::string out = absl::StrCat(base_, "/out");
  ASSERT_OK_AND_ASSIGN(struct stat of_out, StatAt(DirFd::kCwd, out));
  ASSERT_OK_AND_ASSIGN(SubvolInfo sv_info, InfoAt(root_, "sv"));
  ASSERT_OK_AND_ASSIGN(SubvolInfo out_info, InfoAt(DirFd::kCwd, out));
  ASSERT_OK_AND_ASSIGN(Handle file_handle, HandleOf(root_, "sv/file"));

  ASSERT_THAT(DropCaches(Src()), IsOk());

  ASSERT_OK_AND_ASSIGN(
      FileDescriptor opened_sv,
      BackingOpenByHandleAt(
          root_,
          Handle::Btrfs(BTRFS_FIRST_FREE_OBJECTID, sv_info.treeid, 0).get(),
          O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(struct stat of_opened_sv, BackingFstat(opened_sv));
  EXPECT_EQ(of_opened_sv.st_dev, of_sv.st_dev);
  EXPECT_EQ(of_opened_sv.st_ino, of_sv.st_ino);
  ASSERT_OK_AND_ASSIGN(struct stat of_sv_parent, StatAt(opened_sv, ".."));
  EXPECT_EQ(of_sv_parent.st_dev, of_root.st_dev);
  EXPECT_EQ(of_sv_parent.st_ino, of_root.st_ino);
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor opened_file,
      BackingOpenByHandleAt(root_, file_handle.get(), O_RDONLY));
  ASSERT_OK_AND_ASSIGN(struct stat of_opened_file, BackingFstat(opened_file));
  EXPECT_EQ(of_opened_file.st_dev, of_file.st_dev);
  EXPECT_EQ(of_opened_file.st_ino, of_file.st_ino);
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor opened_out,
      BackingOpenByHandleAt(
          root_,
          Handle::Btrfs(BTRFS_FIRST_FREE_OBJECTID, out_info.treeid, 0).get(),
          O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(struct stat of_opened_out, BackingFstat(opened_out));
  EXPECT_EQ(of_opened_out.st_dev, of_out.st_dev);
  EXPECT_EQ(StatErrno(opened_out, ".."), ENOENT);
}

// B6. A subvolume made in the host while the clone is held shows through it
// at once, as B1-B3 say. Made, deleted and made again under the same name,
// it gets a higher tree id each time: create_subvol takes the next of the
// tree root's free_objectid (fs/btrfs/disk-io.c:btrfs_get_free_objectid),
// which only grows while the filesystem is mounted.
TEST_F(SubvolFactsTest, ASubvolumeMadeWhileTheCloneIsHeldShowsWithANewTreeId) {
  ASSERT_THAT(subvolumes_.Create(Src(), "sv"), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat of_root, BackingFstat(root_));
  ASSERT_OK_AND_ASSIGN(struct stat first, StatAt(root_, "sv"));
  EXPECT_EQ(first.st_ino, BTRFS_FIRST_FREE_OBJECTID);
  EXPECT_NE(first.st_dev, of_root.st_dev);
  ASSERT_OK_AND_ASSIGN(SubvolInfo first_info, InfoAt(root_, "sv"));
  EXPECT_THAT(
      DirentInos(root_, "."),
      IsOkAndHolds(UnorderedElementsAre(Pair("sv", first_info.treeid))));

  ASSERT_THAT(subvolumes_.Delete(Src(), "sv"), IsOk());
  EXPECT_EQ(StatErrno(root_, "sv"), ENOENT);
  ASSERT_THAT(subvolumes_.Create(Src(), "sv"), IsOk());

  ASSERT_OK_AND_ASSIGN(SubvolInfo second_info, InfoAt(root_, "sv"));
  EXPECT_GT(second_info.treeid, first_info.treeid);
  EXPECT_NE(Uuid(second_info.uuid), Uuid(first_info.uuid));
  EXPECT_THAT(
      DirentInos(root_, "."),
      IsOkAndHolds(UnorderedElementsAre(Pair("sv", second_info.treeid))));
}

// B6. A snapshot gets a fresh uuid and a new tree id, and its source's uuid
// as parent_uuid (fs/btrfs/transaction.c:create_pending_snapshot).
TEST_F(SubvolFactsTest, ASnapshotHasAFreshUuidAndItsSourcesAsParentUuid) {
  ASSERT_THAT(subvolumes_.Create(Src(), "sv"), IsOk());
  ASSERT_THAT(subvolumes_.Snapshot(InSrc("sv"), Src(), "snap"), IsOk());

  ASSERT_OK_AND_ASSIGN(SubvolInfo sv, InfoAt(root_, "sv"));
  ASSERT_OK_AND_ASSIGN(SubvolInfo snap, InfoAt(root_, "snap"));
  EXPECT_GT(snap.treeid, sv.treeid);
  EXPECT_NE(Uuid(snap.uuid), Uuid(sv.uuid));
  EXPECT_THAT(Uuid(snap.uuid), Not(Each(0)));
  EXPECT_EQ(Uuid(snap.parent_uuid), Uuid(sv.uuid));
}

// B7. A subvolume deleted in the host while the clone is held: its name is
// gone through the clone. A descriptor held on its root still fstats, but
// fs/btrfs/inode.c:btrfs_delete_subvolume marked the inode S_DEAD, so
// getdents is ENOENT (fs/readdir.c:iterate_dir), and it set the root's refs
// to 0, so GET_SUBVOL_INFO is ENOENT (fs/btrfs/disk-io.c:btrfs_get_root_ref
// with check_ref). Handles of its root and of a file in it are ESTALE: the
// same ENOENT from btrfs_get_dentry, which do_handle_to_path turns into it.
TEST_F(SubvolFactsTest, ASubvolumeDeletedWhileTheCloneIsHeldGoesStale) {
  ASSERT_THAT(subvolumes_.Create(Src(), "sv"), IsOk());
  ASSERT_THAT(WriteFile(InSrc("sv/file")), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       BackingOpenat(root_, "sv", O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(Handle root_handle, HandleOf(root_, "sv"));
  ASSERT_OK_AND_ASSIGN(Handle file_handle, HandleOf(root_, "sv/file"));
  ASSERT_EQ(OpenErrno(root_, root_handle), 0);
  ASSERT_EQ(OpenErrno(root_, file_handle), 0);

  ASSERT_THAT(subvolumes_.Delete(Src(), "sv"), IsOk());

  EXPECT_EQ(StatErrno(root_, "sv"), ENOENT);
  ASSERT_OK_AND_ASSIGN(struct stat of_held, BackingFstat(held));
  EXPECT_EQ(of_held.st_ino, BTRFS_FIRST_FREE_OBJECTID);
  // chosen: room for a record; the call fails before it writes any.
  constexpr size_t kRecordBytes = 1024;
  std::array<char, kRecordBytes> buf = {};
  EXPECT_EQ(
      StatusToErrno(BackingGetdents64(held, buf.data(), buf.size()).status()),
      ENOENT);
  EXPECT_EQ(StatusToErrno(InfoOf(held).status()), ENOENT);
  EXPECT_EQ(OpenErrno(root_, root_handle), ESTALE);
  EXPECT_EQ(OpenErrno(root_, file_handle), ESTALE);
}

// The inotify events queued on `inotify` (IN_NONBLOCK), by mask; none if
// it has none.
absl::StatusOr<std::vector<uint32_t>> Events(const FileDescriptor &inotify) {
  // chosen: room for more events than any test here expects.
  constexpr size_t kEventBufferBytes = 4096;
  alignas(inotify_event) std::array<char, kEventBufferBytes> buf = {};
  absl::StatusOr<size_t> n = BackingRead(inotify, buf.data(), buf.size());
  if (!n.ok() && StatusToErrno(n.status()) == EAGAIN) {
    return std::vector<uint32_t>();
  }
  RETURN_IF_ERROR(n.status());
  std::vector<uint32_t> masks;
  for (size_t at = 0; at < *n;) {
    const auto *event = reinterpret_cast<const inotify_event *>(&buf[at]);
    masks.push_back(event->mask);
    at += sizeof(inotify_event) + event->len;
  }
  return masks;
}

// What tells dcfs a root it pins (an O_PATH descriptor) is dead: deleting
// it, by BTRFS_IOC_SNAP_DESTROY or rmdir(2) (B8), queues no event on it.
// IN_DELETE_SELF needs the unlinked inode's last link gone
// (fs/dcache.c:dentry_unlink_inode), which btrfs_delete_subvolume
// (fs/btrfs/inode.c) leaves; fanotify's FAN_DELETE_SELF is the same hook
// (include/linux/fsnotify.h:fsnotify_inoderemove). Nor does a statx of the
// pin change: the same link count, attributes and mask.
TEST_F(SubvolFactsTest, DeletingAPinnedRootSignalsNothingOnIt) {
  for (bool by_rmdir : {false, true}) {
    std::string name = by_rmdir ? "removed" : "destroyed";
    ASSERT_THAT(subvolumes_.Create(Src(), name), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor pin,
                         BackingOpenat(root_, name, O_PATH | O_DIRECTORY));
    ASSERT_OK_AND_ASSIGN(
        struct statx before,
        BackingStatx(pin, "", AT_EMPTY_PATH, STATX_BASIC_STATS));
    ASSERT_OK_AND_ASSIGN(FileDescriptor inotify,
                         syscalls::inotify_init1(IN_NONBLOCK));
    ASSERT_THAT(
        syscalls::inotify_add_watch(inotify, InSrc(name), IN_ALL_EVENTS),
        IsOk());

    if (by_rmdir) {
      ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, InSrc(name), AT_REMOVEDIR),
                  IsOk());
      subvolumes_.Forget(Src(), name);
    } else {
      ASSERT_THAT(subvolumes_.Delete(Src(), name), IsOk());
    }

    EXPECT_EQ(StatErrno(root_, name), ENOENT) << name;
    EXPECT_THAT(Events(inotify), IsOkAndHolds(IsEmpty())) << name;
    ASSERT_OK_AND_ASSIGN(
        struct statx after,
        BackingStatx(pin, "", AT_EMPTY_PATH, STATX_BASIC_STATS));
    EXPECT_EQ(after.stx_nlink, before.stx_nlink) << name;
    EXPECT_EQ(after.stx_attributes, before.stx_attributes) << name;
    EXPECT_EQ(after.stx_attributes_mask, before.stx_attributes_mask) << name;
    EXPECT_EQ(after.stx_mask, before.stx_mask) << name;
  }
}

// What B7's two answers for a dead root cost on a live pinned one, in the
// cost cgroup's reads of vdb with the caches dropped: an fstat of the pin
// reads nothing. GET_SUBVOL_INFO searches the root tree for the back
// reference (fs/btrfs/ioctl.c:btrfs_ioctl_get_subvol_info): here that tree
// is its root node, kept in memory, so nothing is read; one of many
// subvolumes has leaves that can be. getdents of a root spanning leaves
// reads them (fs/btrfs/inode.c:btrfs_real_readdir), as the control does.
TEST_F(SubvolFactsTest, WhatAskingALivePinnedRootReads) {
  ASSERT_THAT(subvolumes_.Create(Src(), "sv"), IsOk());
  // chosen: names enough for several 16 KiB leaves (each file is an inode
  // item, an inode ref, a dir item and a dir index).
  constexpr int kNames = 400;
  for (int i = 0; i < kNames; ++i) {
    ASSERT_THAT(WriteFile(InSrc(absl::StrCat("sv/file-", i))), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(FileDescriptor pin,
                       BackingOpenat(root_, "sv", O_PATH | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(FileDescriptor dir,
                       BackingOpenat(root_, "sv", O_RDONLY | O_DIRECTORY));
  // The read requests `fn` costs after the caches are dropped.
  auto reads = [&](auto fn) -> absl::StatusOr<uint64_t> {
    RETURN_IF_ERROR(DropCachesQuiesced(Src()));
    ASSIGN_OR_RETURN(uint64_t before, CostCgroupReadRequests("vdb"));
    RETURN_IF_ERROR(fn());
    ASSIGN_OR_RETURN(uint64_t after, CostCgroupReadRequests("vdb"));
    return after - before;
  };
  EXPECT_THAT(reads([&] { return BackingFstat(pin).status(); }),
              IsOkAndHolds(0u));
  EXPECT_THAT(reads([&] { return InfoOf(dir).status(); }), IsOkAndHolds(0u));
  // chosen: one getdents64 call's worth, enough to reach a leaf.
  constexpr size_t kRecordBytes = 32768;
  std::vector<char> buf(kRecordBytes);
  EXPECT_THAT(reads([&] {
                return BackingGetdents64(dir, buf.data(), buf.size()).status();
              }),
              IsOkAndHolds(Not(0u)));
  EXPECT_THAT(
      reads([&] {
        return StatAt(root_, absl::StrCat("sv/file-", kNames - 1)).status();
      }),
      IsOkAndHolds(Not(0u)))
      << "the counter is blind";
}

// What a decode of a pinned root's handle costs, with a root tree of many
// subvolumes and the caches dropped: fs/btrfs/export.c:btrfs_get_dentry
// takes the root from memory (fs/btrfs/disk-io.c:btrfs_get_root_ref,
// btrfs_lookup_fs_root, before any read) and the pinned inode from the
// inode cache (btrfs_iget), so it reads nothing, while GET_SUBVOL_INFO,
// the control, reads the root tree's leaves. Once the subvolume is deleted
// the decode is ESTALE with the pin still held: btrfs_get_root_ref refuses
// a root of no references (check_ref) before it reaches the inode.
TEST_F(SubvolFactsTest, DecodingAPinnedRootsHandleReadsNothingAndSeesItsEnd) {
  // chosen: enough subvolumes that the root tree, which holds a root item
  // and two references for each, has leaves below its root node.
  constexpr int kSubvolumes = 200;
  for (int i = 0; i < kSubvolumes; ++i) {
    ASSERT_THAT(subvolumes_.Create(Src(), absl::StrCat("many-", i)), IsOk());
  }
  ASSERT_THAT(subvolumes_.Create(Src(), "sv"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor pin,
                       BackingOpenat(root_, "sv", O_PATH | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(FileDescriptor dir,
                       BackingOpenat(root_, "sv", O_RDONLY | O_DIRECTORY));
  // The handle name_to_handle_at gives, with its generation, as
  // PinBoundary keeps it for CheckPinLive.
  ASSERT_OK_AND_ASSIGN(Handle handle, HandleOf(root_, "sv"));
  // The read requests `fn` costs after the caches are dropped.
  auto reads = [&](auto fn) -> absl::StatusOr<uint64_t> {
    RETURN_IF_ERROR(DropCachesQuiesced(Src()));
    ASSIGN_OR_RETURN(uint64_t before, CostCgroupReadRequests("vdb"));
    RETURN_IF_ERROR(fn());
    ASSIGN_OR_RETURN(uint64_t after, CostCgroupReadRequests("vdb"));
    return after - before;
  };
  EXPECT_THAT(
      reads([&] {
        return BackingOpenByHandleAt(root_, handle.get(), O_PATH).status();
      }),
      IsOkAndHolds(0u));
  EXPECT_THAT(reads([&] { return InfoOf(dir).status(); }),
              IsOkAndHolds(Not(0u)))
      << "the counter is blind, or the root tree has no leaves";

  ASSERT_THAT(subvolumes_.Delete(Src(), "sv"), IsOk());
  EXPECT_EQ(OpenErrno(root_, handle), ESTALE);
  ASSERT_OK_AND_ASSIGN(struct stat of_pin, BackingFstat(pin));
  EXPECT_EQ(of_pin.st_ino, BTRFS_FIRST_FREE_OBJECTID) << "still pinned";
}

// B8. rmdir(2) of an empty subvolume deletes it: fs/btrfs/inode.c:btrfs_rmdir
// calls btrfs_delete_subvolume for inode 256. One that holds a file is
// ENOTEMPTY, and stays.
TEST_F(SubvolFactsTest, RmdirOfAnEmptySubvolumeThroughTheCloneDeletesIt) {
  ASSERT_THAT(subvolumes_.Create(Src(), "empty"), IsOk());
  ASSERT_THAT(subvolumes_.Create(Src(), "full"), IsOk());
  ASSERT_THAT(WriteFile(InSrc("full/file")), IsOk());

  EXPECT_THAT(BackingUnlinkat(root_, "empty", AT_REMOVEDIR), IsOk());
  subvolumes_.Forget(Src(), "empty");
  EXPECT_EQ(StatusToErrno(BackingUnlinkat(root_, "full", AT_REMOVEDIR)),
            ENOTEMPTY);

  EXPECT_EQ(StatErrno(DirFd::kCwd, InSrc("empty")), ENOENT);
  EXPECT_EQ(StatErrno(DirFd::kCwd, InSrc("full")), 0);
}

// B9. A subvolume inside a subvolume is one of its own as B1-B4 say, relative
// to its parent: inode 256 on a third device, listed in its parent with its
// tree id, linked in its parent's tree at the parent's root directory
// (GET_SUBVOL_INFO's parent_id and dirid), and its handle opens.
TEST_F(SubvolFactsTest, ANestedSubvolumeIsOneOfItsOwnRelativeToItsParent) {
  ASSERT_THAT(subvolumes_.Create(Src(), "a"), IsOk());
  ASSERT_THAT(subvolumes_.Create(InSrc("a"), "b"), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat of_root, BackingFstat(root_));
  ASSERT_OK_AND_ASSIGN(struct stat of_a, StatAt(root_, "a"));
  ASSERT_OK_AND_ASSIGN(SubvolInfo a, InfoAt(root_, "a"));

  ASSERT_OK_AND_ASSIGN(struct stat of_b, StatAt(root_, "a/b"));
  EXPECT_EQ(of_b.st_ino, BTRFS_FIRST_FREE_OBJECTID);
  EXPECT_NE(of_b.st_dev, of_a.st_dev);
  EXPECT_NE(of_b.st_dev, of_root.st_dev);
  ASSERT_OK_AND_ASSIGN(SubvolInfo b, InfoAt(root_, "a/b"));
  EXPECT_NE(b.treeid, a.treeid);
  EXPECT_EQ(b.parent_id, a.treeid);
  EXPECT_EQ(b.dirid, BTRFS_FIRST_FREE_OBJECTID);
  EXPECT_THAT(DirentInos(root_, "a"),
              IsOkAndHolds(UnorderedElementsAre(Pair("b", b.treeid))));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor opened,
      BackingOpenByHandleAt(
          root_, Handle::Btrfs(BTRFS_FIRST_FREE_OBJECTID, b.treeid, 0).get(),
          O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(struct stat of_opened, BackingFstat(opened));
  EXPECT_EQ(of_opened.st_dev, of_b.st_dev);
}

// B9, for S3's nested subvolumes: ".." of b's root is a's root, inode 256 on
// a's own st_dev (fs/btrfs/inode.c:btrfs_getattr gives root->anon_dev), and
// a's ".." is the clone's root: fs/namei.c:follow_dotdot takes d_parent. b
// opened by handle walks up the same, warm or with no dentry cached, when
// fs/exportfs/expfs.c:exportfs_decode_fh_raw reconnects b through
// fs/btrfs/export.c:btrfs_get_parent, which reads b's ROOT_BACKREF for a's
// tree and dirid. The control, a plain directory in a, has a's root as "..".
TEST_F(SubvolFactsTest, DotDotOfANestedSubvolumeIsItsParentsRoot) {
  ASSERT_THAT(subvolumes_.Create(Src(), "a"), IsOk());
  ASSERT_THAT(subvolumes_.Create(InSrc("a"), "b"), IsOk());
  ASSERT_THAT(Mkdir(InSrc("a/plain")), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat of_root, BackingFstat(root_));
  ASSERT_OK_AND_ASSIGN(struct stat of_a, StatAt(root_, "a"));
  ASSERT_OK_AND_ASSIGN(struct stat of_b, StatAt(root_, "a/b"));
  ASSERT_OK_AND_ASSIGN(struct stat of_plain, StatAt(root_, "a/plain"));
  ASSERT_OK_AND_ASSIGN(SubvolInfo b, InfoAt(root_, "a/b"));
  EXPECT_EQ(of_a.st_ino, BTRFS_FIRST_FREE_OBJECTID);
  EXPECT_NE(of_a.st_dev, of_b.st_dev);
  EXPECT_NE(of_a.st_dev, of_root.st_dev);
  std::vector<Place> up_from_b = {PlaceOf(of_b), PlaceOf(of_a),
                                  PlaceOf(of_root)};
  Handle b_handle = Handle::Btrfs(BTRFS_FIRST_FREE_OBJECTID, b.treeid, 0);

  // Every descriptor is closed before the drop, so no dentry stays pinned.
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor plain,
        BackingOpenat(root_, "a/plain", O_RDONLY | O_DIRECTORY));
    ASSERT_OK_AND_ASSIGN(std::vector<Place> up_from_plain, UpFrom(plain, 1));
    EXPECT_THAT(up_from_plain, ElementsAre(PlaceOf(of_plain), PlaceOf(of_a)));
    ASSERT_OK_AND_ASSIGN(FileDescriptor by_path,
                         BackingOpenat(root_, "a/b", O_RDONLY | O_DIRECTORY));
    ASSERT_OK_AND_ASSIGN(std::vector<Place> up_by_path, UpFrom(by_path, 2));
    EXPECT_EQ(up_by_path, up_from_b);
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor by_handle,
        BackingOpenByHandleAt(root_, b_handle.get(), O_RDONLY | O_DIRECTORY));
    ASSERT_OK_AND_ASSIGN(std::vector<Place> up_by_handle, UpFrom(by_handle, 2));
    EXPECT_EQ(up_by_handle, up_from_b);
  }

  ASSERT_THAT(DropCaches(Src()), IsOk());

  ASSERT_OK_AND_ASSIGN(
      FileDescriptor cold,
      BackingOpenByHandleAt(root_, b_handle.get(), O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(std::vector<Place> up_cold, UpFrom(cold, 2));
  EXPECT_EQ(up_cold, up_from_b);
}

// B9. A snapshot of `a` shows, where a/b (a subvolume) was, an empty
// placeholder made by fs/btrfs/inode.c:new_simple_dir: inode 2
// (BTRFS_EMPTY_SUBVOL_DIR_OBJECTID), mode 0755, with fs/libfs.c's
// simple_dir_inode_operations and simple_dir_operations. They have no
// getattr, so its st_dev is the superblock's s_dev
// (fs/stat.c:generic_fillattr), which differs from its parent's as a
// subvolume's does, and statx gives no STATX_SUBVOL; and no ioctl, so
// GET_SUBVOL_INFO is ENOTTY (fs/ioctl.c:vfs_ioctl). Its handle names
// objectid 2, which does not decode (fs/btrfs/export.c:btrfs_get_dentry).
TEST_F(SubvolFactsTest, ASnapshotShowsAnEmptyPlaceholderForANestedSubvolume) {
  ASSERT_THAT(MakeSnapshotOfANest(), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat of_root, BackingFstat(root_));
  ASSERT_OK_AND_ASSIGN(struct stat of_snap, StatAt(root_, "snap"));
  ASSERT_OK_AND_ASSIGN(SubvolInfo snap, InfoAt(root_, "snap"));
  ASSERT_OK_AND_ASSIGN(uint64_t host_mount, MountId(DirFd::kCwd, Src()));

  ASSERT_OK_AND_ASSIGN(struct stat of_b, StatAt(root_, "snap/b"));
  EXPECT_EQ(of_b.st_mode, static_cast<mode_t>(S_IFDIR | 0755));
  EXPECT_EQ(of_b.st_ino, uint64_t{BTRFS_EMPTY_SUBVOL_DIR_OBJECTID});
  EXPECT_NE(of_b.st_dev, of_snap.st_dev);
  EXPECT_NE(of_b.st_dev, of_root.st_dev);
  EXPECT_THAT(MountinfoDevice(host_mount),
              IsOkAndHolds(DeviceName(of_b.st_dev)));
  EXPECT_THAT(DirentInos(root_, "snap/b"), IsOkAndHolds(IsEmpty()));
  ASSERT_OK_AND_ASSIGN(
      struct statx stx,
      BackingStatx(root_, "snap/b", AT_SYMLINK_NOFOLLOW, STATX_SUBVOL));
  EXPECT_EQ(stx.stx_mask & STATX_SUBVOL, 0U);
  ASSERT_OK_AND_ASSIGN(FileDescriptor b,
                       BackingOpenat(root_, "snap/b", O_RDONLY | O_DIRECTORY));
  EXPECT_EQ(StatusToErrno(InfoOf(b).status()), ENOTTY);

  ASSERT_OK_AND_ASSIGN(Handle handle, HandleOf(root_, "snap/b"));
  EXPECT_EQ(handle.objectid(), uint64_t{BTRFS_EMPTY_SUBVOL_DIR_OBJECTID});
  EXPECT_EQ(handle.root(), snap.treeid);
  EXPECT_EQ(OpenErrno(root_, handle), ESTALE);
}

// B9. The placeholder is made anew at each lookup that finds no dentry of
// it, and its dentry is never kept unused (fs/btrfs/inode.c:
// btrfs_dentry_delete), so a stat with no cache dropped already shows the
// parent's new owner and atime. Its fields are new_simple_dir's through
// fs/stat.c:generic_fillattr: mode 040755; nlink 1, size, blocks and rdev 0
// (fs/inode.c:inode_init_always_gfp); blksize the superblock's, as its
// parent's; ctime and mtime one time, the coarse clock then
// (fs/inode.c:inode_set_ctime_current; btrfs is FS_MGTIME); no birth time
// (its i_otime no statx reports). What dcfs serves for one is made the same
// way (DirCacheFS::PlaceholderAttr).
TEST_F(SubvolFactsTest, APlaceholderIsMadeAnewAtEachInstantiation) {
  ASSERT_THAT(MakeSnapshotOfANest(), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat first, StatAt(root_, "snap/b"));
  ASSERT_OK_AND_ASSIGN(struct stat of_snap, StatAt(root_, "snap"));
  EXPECT_EQ(first.st_uid, of_snap.st_uid);
  ASSERT_NE(of_snap.st_uid, kNobody);

  ASSERT_THAT(
      BackingFchownat(root_, "snap", kNobody, kNobody, AT_SYMLINK_NOFOLLOW),
      IsOk());
  // chosen: an atime no clock gives now.
  constexpr struct timespec kAtime = {.tv_sec = 1000000000, .tv_nsec = 7};
  struct timespec times[2] = {kAtime, {.tv_sec = 0, .tv_nsec = UTIME_OMIT}};
  ASSERT_THAT(BackingUtimensat(root_, "snap", times, AT_SYMLINK_NOFOLLOW),
              IsOk());
  ASSERT_OK_AND_ASSIGN(
      struct statx parent,
      BackingStatx(root_, "snap", AT_SYMLINK_NOFOLLOW, STATX_BASIC_STATS));

  ASSERT_OK_AND_ASSIGN(struct timespec before,
                       syscalls::clock_gettime(CLOCK_REALTIME_COARSE));
  ASSERT_OK_AND_ASSIGN(struct statx again,
                       BackingStatx(root_, "snap/b", AT_SYMLINK_NOFOLLOW,
                                    STATX_BASIC_STATS | STATX_BTIME));
  ASSERT_OK_AND_ASSIGN(struct timespec after,
                       syscalls::clock_gettime(CLOCK_REALTIME));
  EXPECT_EQ(again.stx_ino, uint64_t{BTRFS_EMPTY_SUBVOL_DIR_OBJECTID});
  EXPECT_EQ(again.stx_mode, S_IFDIR | 0755);
  EXPECT_EQ(again.stx_nlink, 1U);
  EXPECT_EQ(again.stx_size, 0U);
  EXPECT_EQ(again.stx_blocks, 0U);
  EXPECT_EQ(again.stx_rdev_major, 0U);
  EXPECT_EQ(again.stx_rdev_minor, 0U);
  EXPECT_EQ(again.stx_blksize, parent.stx_blksize);
  EXPECT_EQ(again.stx_uid, kNobody);
  EXPECT_EQ(again.stx_gid, kNobody);
  EXPECT_EQ(again.stx_atime.tv_sec, kAtime.tv_sec);
  EXPECT_EQ(again.stx_atime.tv_nsec, static_cast<uint32_t>(kAtime.tv_nsec));
  EXPECT_EQ(again.stx_mtime.tv_sec, again.stx_ctime.tv_sec);
  EXPECT_EQ(again.stx_mtime.tv_nsec, again.stx_ctime.tv_nsec);
  // The time of this lookup, between the clocks read around it, and no
  // earlier than the parent's change: the coarse clock btrfs reads is never
  // behind a fine time already handed out
  // (kernel/time/timekeeping.c:ktime_get_coarse_real_ts64_mg).
  std::pair ctime(again.stx_ctime.tv_sec, again.stx_ctime.tv_nsec);
  EXPECT_GE(ctime,
            std::pair(parent.stx_ctime.tv_sec, parent.stx_ctime.tv_nsec));
  EXPECT_GE(ctime,
            std::pair(before.tv_sec, static_cast<uint32_t>(before.tv_nsec)));
  EXPECT_LE(ctime,
            std::pair(after.tv_sec, static_cast<uint32_t>(after.tv_nsec)));
  EXPECT_EQ(again.stx_mask & STATX_BTIME, 0U);
}

// B9. A placeholder held open is not made anew: its dentry is in use, which
// fs/btrfs/inode.c:btrfs_dentry_delete never drops, so after a change of
// its parent's owner the held descriptor's fstat gives the instance it was,
// owner and times. A stat by name finds the held dentry too (fs/namei.c:
// lookup_fast); dcfs makes an instance at each LOOKUP of the name, so it
// follows the held descriptor, not the name (DirCacheFS::PlaceholderAttr).
TEST_F(SubvolFactsTest, AHeldPlaceholderIsNotMadeAnew) {
  ASSERT_THAT(MakeSnapshotOfANest(), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       BackingOpenat(root_, "snap/b", O_PATH | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(struct stat before, BackingFstat(held));
  ASSERT_NE(before.st_uid, kNobody);
  // A placeholder made anew is stamped with the coarse clock then: past the
  // tick of this one, or it could have the same times, held or new.
  ASSERT_THAT(WaitForTheClockPast(Src(), before.st_ctim), IsOk());
  ASSERT_THAT(
      BackingFchownat(root_, "snap", kNobody, kNobody, AT_SYMLINK_NOFOLLOW),
      IsOk());
  for (bool by_name : {false, true}) {
    SCOPED_TRACE(by_name ? "by name" : "held");
    ASSERT_OK_AND_ASSIGN(struct stat after, by_name ? StatAt(root_, "snap/b")
                                                    : BackingFstat(held));
    EXPECT_EQ(after.st_uid, before.st_uid);
    EXPECT_EQ(after.st_gid, before.st_gid);
    EXPECT_EQ(after.st_ctim.tv_sec, before.st_ctim.tv_sec);
    EXPECT_EQ(after.st_ctim.tv_nsec, before.st_ctim.tv_nsec);
    EXPECT_EQ(after.st_mtim.tv_sec, before.st_mtim.tv_sec);
    EXPECT_EQ(after.st_mtim.tv_nsec, before.st_mtim.tv_nsec);
  }
}

// B9. Nothing can be made in the placeholder: mkdir is EPERM, as
// simple_dir_inode_operations has no mkdir (fs/namei.c:vfs_mkdir); a create
// is EACCES, as it has no create (fs/namei.c:lookup_open); a rename into it
// is EPERM (fs/btrfs/inode.c:btrfs_rename refuses a new_dir of inode 2).
TEST_F(SubvolFactsTest, NothingCanBeMadeInASnapshotsPlaceholder) {
  ASSERT_THAT(MakeSnapshotOfANest(), IsOk());

  EXPECT_EQ(StatusToErrno(BackingMkdirat(root_, "snap/b/dir", 0755)), EPERM);
  EXPECT_EQ(StatusToErrno(BackingOpenat(root_, "snap/b/file",
                                        O_CREAT | O_EXCL | O_WRONLY, 0644)
                              .status()),
            EACCES);
  EXPECT_EQ(StatusToErrno(
                BackingRenameat2(root_, "snap/file", root_, "snap/b/file", 0)),
            EPERM);
  EXPECT_THAT(DirentInos(root_, "snap/b"), IsOkAndHolds(IsEmpty()));
}

// The same facts across an unmount, on a btrfs (vdc) the test mounts itself:
// the tree id, uuid and otransid are on disk, in the root item
// (fs/btrfs/ioctl.c:btrfs_ioctl_get_subvol_info reads them there), and a
// handle built from the tree id alone opens the subvolume after the mount.
// No clone: the clone would keep the superblock alive across the unmount.
class SubvolRemountFactsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(mount_point_,
                         MakeTempDirectory("/tmp", "subvol_remount"));
    ASSERT_THAT(Mount(), IsOk());
  }

  // The subvolumes are deleted on the mounted disk, and the mount point is
  // removed only once the mount is gone.
  void TearDown() override {
    if (!mounted_) EXPECT_THAT(Mount(), IsOk());
    if (mounted_) {
      subvolumes_.DeleteAll();
      EXPECT_THAT(Unmount(), IsOk());
    }
    if (!mounted_) RemoveAll(mount_point_);
  }

  absl::Status Mount() {
    RETURN_IF_ERROR(
        BackingMount("/dev/vdc", mount_point_, "btrfs", 0, nullptr));
    mounted_ = true;
    return absl::OkStatus();
  }
  absl::Status Unmount() {
    RETURN_IF_ERROR(BackingUmount2(mount_point_, 0));
    mounted_ = false;
    return absl::OkStatus();
  }

  std::string mount_point_;
  bool mounted_ = false;
  MadeSubvolumes subvolumes_;
};

TEST_F(SubvolRemountFactsTest, TreeIdUuidAndOtransidSurviveAnUnmount) {
  ASSERT_THAT(subvolumes_.Create(mount_point_, "kept"), IsOk());
  std::string kept = absl::StrCat(mount_point_, "/kept");
  ASSERT_OK_AND_ASSIGN(SubvolInfo before, InfoAt(DirFd::kCwd, kept));

  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_THAT(Mount(), IsOk());

  ASSERT_OK_AND_ASSIGN(SubvolInfo after, InfoAt(DirFd::kCwd, kept));
  EXPECT_EQ(after.treeid, before.treeid);
  EXPECT_EQ(Uuid(after.uuid), Uuid(before.uuid));
  EXPECT_EQ(after.otransid, before.otransid);
  ASSERT_OK_AND_ASSIGN(FileDescriptor top, OpenDirectory(mount_point_));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor opened,
      BackingOpenByHandleAt(
          top, Handle::Btrfs(BTRFS_FIRST_FREE_OBJECTID, before.treeid, 0).get(),
          O_RDONLY | O_DIRECTORY));
  EXPECT_THAT(InfoOf(opened),
              IsOkAndHolds(Field(&SubvolInfo::treeid, Eq(before.treeid))));
}

// F1346 (b)(v): a root item written whole with an all-zero uuid and
// otransid 0, as btrfs-progs left on tree 5 (mkfs.btrfs v3.12 to v4.15,
// btrfs-convert before v6.10) and on btrfs-convert's image subvolume
// (before v6.10). No tool in the guest writes one (formal/README.md, "The
// identity model", gives the sources), so the test zeroes them on the
// unmounted disk. The kernel reports the item as it is and writes it back
// as it is (fs/btrfs/root-tree.c:btrfs_read_root_item draws a uuid only for
// an item an older kernel wrote; btrfs_update_root), across remounts.
TEST_F(SubvolRemountFactsTest, AnAllZeroUuidIsReportedAndKeptAsItIs) {
  ASSERT_THAT(subvolumes_.Create(mount_point_, "converted"), IsOk());
  std::string converted = absl::StrCat(mount_point_, "/converted");
  ASSERT_OK_AND_ASSIGN(SubvolInfo made, InfoAt(DirFd::kCwd, converted));
  constexpr std::array<uint8_t, BTRFS_UUID_SIZE> kZeros = {};
  ASSERT_NE(Uuid(made.uuid), kZeros);
  ASSERT_NE(made.otransid, 0U);
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_THAT(EditRootItem("/dev/vdc", made.treeid,
                           [](btrfs_root_item &item) {
                             absl::c_fill(item.uuid, 0);
                             item.otransid = 0;
                           }),
              IsOk());
  ASSERT_THAT(Mount(), IsOk());

  ASSERT_OK_AND_ASSIGN(SubvolInfo read, InfoAt(DirFd::kCwd, converted));
  EXPECT_EQ(read.treeid, made.treeid);
  EXPECT_EQ(Uuid(read.uuid), kZeros);
  EXPECT_EQ(read.otransid, 0U);
  // A change in its tree: the commit writes its root item back.
  ASSERT_THAT(WriteFile(absl::StrCat(converted, "/file")), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor in_it, OpenDirectory(converted));
  ASSERT_THAT(BackingSyncfs(in_it), IsOk());
  in_it = FileDescriptor();
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_THAT(Mount(), IsOk());

  ASSERT_OK_AND_ASSIGN(SubvolInfo kept, InfoAt(DirFd::kCwd, converted));
  EXPECT_EQ(kept.treeid, made.treeid);
  EXPECT_EQ(Uuid(kept.uuid), kZeros);
  EXPECT_EQ(kept.otransid, 0U);
}

}  // namespace
}  // namespace dcfs
