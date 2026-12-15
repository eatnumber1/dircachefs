// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/files.h"

#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/btrfs_tree.h>
#include <linux/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::Ne;

// A directory of its own on the guest's disk (TEST_TMPDIR).
std::string NewDirectory(std::string_view name) {
  std::string dir =
      absl::StrCat(absl::StripSuffix(::testing::TempDir(), "/"), "/", name);
  EXPECT_THAT(syscalls::mkdir(dir, 0755), IsOk());
  return dir;
}

void Touch(const std::string &path) {
  ASSERT_THAT(syscalls::open(path, O_WRONLY | O_CREAT, 0644), IsOk());
}

TEST(ListDirectoryTest, NamesAreSortedBytesWithoutDots) {
  std::string dir = NewDirectory("names");
  Touch(dir + "/b");
  Touch(dir + "/a\nc");
  Touch(dir + "/\xff");
  EXPECT_THAT(testonly::ListDirectory(dir),
              IsOkAndHolds(ElementsAre("a\nc", "b", "\xff")));
}

TEST(ListDirectoryTest, AMissingDirectoryIsNotFound) {
  EXPECT_THAT(testonly::ListDirectory(absl::StrCat(::testing::TempDir(), "/x")),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST(WriteStringToFileTest, ReplacesTheFileWithTheText) {
  std::string path = NewDirectory("write") + "/f";
  // chosen: more than one 4 KiB page, so the write is not one block.
  constexpr size_t kTextBytes = 10000;
  std::string text(kTextBytes, 'y');
  ASSERT_THAT(testonly::WriteStringToFile(path, "longer, to be replaced"),
              IsOk());
  ASSERT_THAT(testonly::WriteStringToFile(path, text), IsOk());
  EXPECT_THAT(testonly::ReadFileToString(path), IsOkAndHolds(text));
}

TEST(MakeTempDirectoryTest, EachCallMakesANewEmptyDirectory) {
  std::string parent = NewDirectory("temp");
  ASSERT_OK_AND_ASSIGN(std::string first,
                       testonly::MakeTempDirectory(parent, "t."));
  ASSERT_OK_AND_ASSIGN(std::string second,
                       testonly::MakeTempDirectory(parent, "t."));
  EXPECT_NE(first, second);
  EXPECT_TRUE(absl::StartsWith(first, absl::StrCat(parent, "/t.")));
  EXPECT_THAT(testonly::ListDirectory(first), IsOkAndHolds(ElementsAre()));
}

TEST(ReadAllTest, ReadsEverythingUpToTheEnd) {
  // chosen: more than two of ReadAll's 4 KiB reads (files.h), so the loop
  // goes round more than twice; sent in two halves.
  constexpr size_t kContentsBytes = 10000;
  constexpr size_t kHalfBytes = kContentsBytes / 2;
  std::string contents(kContentsBytes, 'x');
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSERT_THAT(syscalls::send(pair.first, contents.data(), kHalfBytes, 0),
              IsOk());
  ASSERT_THAT(syscalls::send(pair.first, contents.data(), kHalfBytes, 0),
              IsOk());
  ASSERT_THAT(pair.first.Close(), IsOk());
  EXPECT_THAT(testonly::ReadAll(pair.second), IsOkAndHolds(contents));
}

// The uuid of the btrfs subvolume `fd` is in (BTRFS_IOC_GET_SUBVOL_INFO).
absl::StatusOr<std::array<uint8_t, BTRFS_UUID_SIZE>> UuidOf(
    const FileDescriptor &fd, bool parent) {
  struct btrfs_ioctl_get_subvol_info_args info = {};
  RETURN_IF_ERROR(
      backing::Ioctl(fd, BTRFS_IOC_GET_SUBVOL_INFO, &info).status());
  return std::to_array(parent ? info.parent_uuid : info.uuid);
}

// The ioctl names `named`, not `fd`: BTRFS_IOC_SNAP_CREATE_V2 on the parent
// directory, naming the subvolume, makes a snapshot of that subvolume (a
// subvolume root, inode 256, whose parent_uuid is the subvolume's uuid), not
// of the tree the parent is in (fs/btrfs/ioctl.c:btrfs_ioctl_snap_create_v2,
// fs/btrfs/transaction.c:create_pending_snapshot, Linux v6.18).
TEST(IoctlNamingDescriptorTest, ASnapshotIsOfTheNamedSubvolume) {
  std::string parent = NewDirectory("ioctl");
  ASSERT_OK_AND_ASSIGN(FileDescriptor dir,
                       syscalls::open(parent, O_RDONLY | O_DIRECTORY));
  struct btrfs_ioctl_vol_args create = {};
  std::string_view("sv").copy(create.name, sizeof(create.name) - 1);
  ASSERT_THAT(backing::Ioctl(dir, BTRFS_IOC_SUBVOL_CREATE, &create), IsOk());
  absl::Cleanup delete_sv = [&dir, &create] {
    EXPECT_THAT(backing::Ioctl(dir, BTRFS_IOC_SNAP_DESTROY, &create), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(FileDescriptor sv,
                       syscalls::open(parent + "/sv", O_RDONLY | O_DIRECTORY));
  struct btrfs_ioctl_vol_args_v2 args = {};
  std::string_view("snap").copy(args.name, sizeof(args.name) - 1);

  ASSERT_THAT(
      testonly::IoctlNamingDescriptor(dir, BTRFS_IOC_SNAP_CREATE_V2, args, sv),
      IsOk());

  absl::Cleanup delete_snap = [&dir] {
    struct btrfs_ioctl_vol_args snap = {};
    std::string_view("snap").copy(snap.name, sizeof(snap.name) - 1);
    EXPECT_THAT(backing::Ioctl(dir, BTRFS_IOC_SNAP_DESTROY, &snap), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor snap,
      syscalls::open(parent + "/snap", O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(struct stat of_snap, backing::Fstat(snap));
  EXPECT_EQ(of_snap.st_ino, BTRFS_FIRST_FREE_OBJECTID);
  ASSERT_OK_AND_ASSIGN(auto sv_uuid, UuidOf(sv, /*parent=*/false));
  EXPECT_THAT(UuidOf(snap, /*parent=*/false), IsOkAndHolds(Ne(sv_uuid)));
  EXPECT_THAT(UuidOf(snap, /*parent=*/true), IsOkAndHolds(sv_uuid));
}

// A clone of /tmp idmapped through a user namespace that maps root to
// kRootOutside shows a directory of root's as kRootOutside's: the namespace
// reached the call as userns_fd. tmpfs allows idmapped mounts (FS_ALLOW_IDMAP,
// mm/shmem.c:shmem_fs_type, Linux v6.18).
TEST(IdmapDetachedMountTest, TheCloneShowsTheMappedOwners) {
  constexpr uid_t kRootOutside = 1000;
  ASSERT_OK_AND_ASSIGN(std::string dir,
                       testonly::MakeTempDirectory("/tmp", "idmap"));
  absl::Cleanup remove = [&dir] {
    EXPECT_THAT(backing::Unlinkat(DirFd::Cwd(), dir, AT_REMOVEDIR), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(FileDescriptor userns,
                       testonly::UserNamespaceMappingRootTo(kRootOutside));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor clone,
      syscalls::open_tree(DirFd::Cwd(), "/tmp", OPEN_TREE_CLONE));

  ASSERT_THAT(testonly::IdmapDetachedMount(clone, userns), IsOk());
  ASSERT_OK_AND_ASSIGN(
      struct stat seen,
      backing::Fstatat(clone, absl::StripPrefix(dir, "/tmp/"), 0));
  EXPECT_EQ(seen.st_uid, kRootOutside);
  EXPECT_EQ(seen.st_gid, kRootOutside);
}

}  // namespace
}  // namespace dcfs
