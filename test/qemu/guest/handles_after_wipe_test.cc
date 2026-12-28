// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A file handle taken through dcfs (what an NFS client holds) reaches its
// object after the cache was deleted, as the backing's own handle does: on
// ext4, xfs and btrfs dcfs makes it of the inode number and the generation
// that the backing's handle has
// (docs/plan/phases/14-identity-from-backing-fs.md). SOURCE is a directory
// inside the disk's filesystem, so there are objects outside it too. And after
// a power loss that gives back a file whose row dcfs had deleted.
#include <asm-generic/errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/magic.h>
#include <linux/mount.h>
#include <linux/stat.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statfs.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "dcfs/migrate.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/exported_handle.h"
#include "test/qemu/guest/forget_harness.h"
#include "test/qemu/guest/fsync_facts.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/wipe_world.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

constexpr mode_t kFileMode = 0600;
// More than any file here has.
constexpr size_t kReadBytes = 16;
// One of each type that a handle is made for, and one that is not in SOURCE's
// own directory.
constexpr std::array<std::string_view, 5> kObjects = {
    "file", "directory", "symlink", "fifo", "directory/nested"};
// Where a FUSE mount's handle has its node id's two halves and its generation
// (fs/fuse/inode.c:fuse_encode_fh).
// Pinned: FuseHandlesTest.TheGenerationInTheHandleIsTheLow32BitsOfTheReply
constexpr size_t kWord = 4;
constexpr size_t kNodeHighAt = 0;
constexpr size_t kNodeLowAt = 4;
constexpr size_t kGenerationAt = 8;
constexpr int kLowBits = 32;
// The node id of the backing's inode N is kDerived + N.
constexpr uint64_t kDerived = uint64_t{1} << 62;
// More than a chunk of xfs's inodes, or the inodes ext4 had free before.
constexpr int kMostFilesUntilReuse = 4096;

class HandlesAfterWipeTest : public testing::TestWithParam<StopHow> {
 protected:
  void SetUp() override {
    std::string name = absl::StrCat(
        testing::UnitTest::GetInstance()->current_test_suite()->name(),
        testing::UnitTest::GetInstance()->current_test_info()->name());
    for (char &c : name) c = c == '/' ? '_' : c;
    dir_ = absl::StrCat(TestTmp(), "/", name);
    ASSERT_THAT(MakeDirectory(dir_), IsOk());
    ASSERT_THAT(MakeDirectory(absl::StrCat(dir_, "/src")), IsOk());
    ASSERT_OK_AND_ASSIGN(world_,
                         WipeWorld::Create(dir_, absl::StrCat(dir_, "/src")));
  }

  // The object by `handle` on the mount as it is now.
  absl::StatusOr<FileDescriptor> Open(const ExportedHandle &handle,
                                      int flags = O_PATH) const {
    ASSIGN_OR_RETURN(
        FileDescriptor mount,
        BackingOpenat(DirFd::kCwd, world_->Mount(), O_RDONLY | O_DIRECTORY));
    return BackingOpenByHandleAt(mount, handle.get(), flags);
  }

  static absl::StatusOr<uint64_t> InoOf(const std::string &path) {
    ASSIGN_OR_RETURN(
        struct statx stx,
        BackingStatx(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW, STATX_INO));
    return stx.stx_ino;
  }
  static absl::StatusOr<uint64_t> InoOf(const FileDescriptor &fd) {
    ASSIGN_OR_RETURN(struct statx stx,
                     BackingStatx(fd, "", AT_EMPTY_PATH, STATX_INO));
    return stx.stx_ino;
  }

  std::string dir_;
  absl_nullable std::unique_ptr<WipeWorld> world_;
};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(HandlesAfterWipeTest, EveryTypeOfObjectIsReached) {
  ASSERT_THAT(WriteStringToFile(world_->Mount("file"), "data"), IsOk());
  ASSERT_THAT(MakeDirectory(world_->Mount("directory")), IsOk());
  ASSERT_THAT(
      BackingSymlinkat("nowhere", DirFd::kCwd, world_->Mount("symlink")),
      IsOk());
  ASSERT_THAT(BackingMknodat(DirFd::kCwd, world_->Mount("fifo"),
                             S_IFIFO | kFileMode, 0),
              IsOk());
  ASSERT_THAT(WriteStringToFile(world_->Mount("directory/nested"), "within"),
              IsOk());
  std::vector<std::pair<std::string_view, ExportedHandle>> handles;
  for (std::string_view name : kObjects) {
    ASSERT_OK_AND_ASSIGN(ExportedHandle handle,
                         ExportedHandle::Of(world_->Mount(name)));
    handles.emplace_back(name, handle);
  }

  ASSERT_THAT(world_->Restart(GetParam(), /*wipe=*/true), IsOk());

  for (const auto &[name, handle] : handles) {
    SCOPED_TRACE(name);
    absl::StatusOr<FileDescriptor> opened = Open(handle);
    if (!opened.ok()) {  // the other types' answers are wanted too
      ADD_FAILURE() << opened.status();
      continue;
    }
    ASSERT_OK_AND_ASSIGN(uint64_t ino, InoOf(world_->Source(name)));
    EXPECT_THAT(InoOf(*opened), IsOkAndHolds(ino));
    // The same handle again, now by the object's name.
    ASSERT_OK_AND_ASSIGN(ExportedHandle again,
                         ExportedHandle::Of(world_->Mount(name)));
    EXPECT_EQ(again.Field(kNodeHighAt, 2 * kWord),
              handle.Field(kNodeHighAt, 2 * kWord));
    EXPECT_EQ(again.Field(kGenerationAt, kWord),
              handle.Field(kGenerationAt, kWord));
  }
}

// What the handle opens can be used before any name of it has been looked up:
// a file is read, and in a directory a name is found.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(HandlesAfterWipeTest, WhatIsReachedIsReadBeforeItsNameIsLookedUp) {
  ASSERT_THAT(MakeDirectory(world_->Mount("directory")), IsOk());
  ASSERT_THAT(WriteStringToFile(world_->Mount("directory/nested"), "within"),
              IsOk());
  ASSERT_OK_AND_ASSIGN(ExportedHandle of_file,
                       ExportedHandle::Of(world_->Mount("directory/nested")));
  ASSERT_OK_AND_ASSIGN(ExportedHandle of_directory,
                       ExportedHandle::Of(world_->Mount("directory")));

  ASSERT_THAT(world_->Restart(GetParam(), /*wipe=*/true), IsOk());

  std::array<char, kReadBytes> buffer{};
  ASSERT_OK_AND_ASSIGN(FileDescriptor file, Open(of_file, O_RDONLY));
  ASSERT_OK_AND_ASSIGN(size_t got,
                       BackingPread(file, buffer.data(), buffer.size(), 0));
  EXPECT_EQ(std::string_view(buffer.data(), got), "within");
  ASSERT_OK_AND_ASSIGN(FileDescriptor directory,
                       Open(of_directory, O_RDONLY | O_DIRECTORY));
  EXPECT_THAT(BackingOpenat(directory, "nested", O_RDONLY).status(), IsOk());
}

// The inode number given to another file while dcfs was stopped: the old
// handle is stale, as the generation is another, and the new file has its own.
// btrfs gives no number twice, and there the file is only gone.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(HandlesAfterWipeTest, AReusedInodeNumberIsStale) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor source,
      BackingOpenat(DirFd::kCwd, world_->Source(), O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(struct statfs fs, BackingFstatfs(source));
  bool reuses = !std::cmp_equal(fs.f_type, BTRFS_SUPER_MAGIC);
  ASSERT_THAT(WriteStringToFile(world_->Mount("old"), "old"), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t ino, InoOf(world_->Source("old")));
  ASSERT_OK_AND_ASSIGN(ExportedHandle old,
                       ExportedHandle::Of(world_->Mount("old")));

  ASSERT_THAT(world_->Stop(GetParam()), IsOk());
  ASSERT_THAT(world_->WipeCache(), IsOk());
  ASSERT_THAT(BackingUnlinkat(source, "old", 0), IsOk());
  std::string reused;
  for (int i = 0; reuses && reused.empty() && i < kMostFilesUntilReuse; ++i) {
    std::string name = absl::StrCat("new", i);
    ASSERT_THAT(WriteStringToFile(world_->Source(name), "new"), IsOk());
    ASSERT_OK_AND_ASSIGN(uint64_t got, InoOf(world_->Source(name)));
    if (got == ino) reused = name;
  }
  ASSERT_EQ(reuses, !reused.empty()) << "no new file has inode " << ino;
  ASSERT_THAT(world_->StartDaemon(), IsOk());

  EXPECT_EQ(StatusToErrno(Open(old).status()), ESTALE);
  if (!reuses) return;
  ASSERT_OK_AND_ASSIGN(ExportedHandle its_own,
                       ExportedHandle::Of(world_->Mount(reused)));
  ASSERT_OK_AND_ASSIGN(FileDescriptor opened, Open(its_own));
  EXPECT_THAT(InoOf(opened), IsOkAndHolds(ino));
}

// A handle that names a directory outside SOURCE, which dcfs never gave out.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(HandlesAfterWipeTest, ADirectoryOutsideSourceIsStale) {
  std::string outside = absl::StrCat(dir_, "/outside");
  ASSERT_THAT(MakeDirectory(outside), IsOk());
  ASSERT_THAT(MakeDirectory(world_->Mount("inside")), IsOk());
  auto made_for =
      [&](const std::string &path) -> absl::StatusOr<ExportedHandle> {
    ASSIGN_OR_RETURN(ExportedHandle handle,
                     ExportedHandle::Of(world_->Mount("inside")));
    ASSIGN_OR_RETURN(uint64_t ino, InoOf(path));
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     BackingOpenat(DirFd::kCwd, path, O_RDONLY));
    uint32_t generation = 0;
    RETURN_IF_ERROR(BackingIoctl<FS_IOC_GETVERSION>(fd, &generation).status());
    uint64_t node = kDerived + ino;
    handle.SetField(kNodeHighAt, kWord, node >> kLowBits);
    handle.SetField(kNodeLowAt, kWord, node);
    handle.SetField(kGenerationAt, kWord, generation);
    return handle;
  };
  ASSERT_OK_AND_ASSIGN(ExportedHandle of_outside, made_for(outside));
  // That a handle made so is one of dcfs's shows on a directory inside.
  ASSERT_OK_AND_ASSIGN(ExportedHandle of_inside,
                       made_for(world_->Source("inside")));

  ASSERT_THAT(world_->Restart(GetParam(), /*wipe=*/true), IsOk());

  EXPECT_THAT(Open(of_inside), IsOk());
  EXPECT_EQ(StatusToErrno(Open(of_outside).status()), ESTALE);
}

class HandlesAfterWipeOfAnotherSourceTest : public testing::Test {
 protected:
  void SetUp() override {
    dir_ = absl::StrCat(
        TestTmp(), "/",
        testing::UnitTest::GetInstance()->current_test_info()->name());
    ASSERT_THAT(MakeDirectory(dir_), IsOk());
    ASSERT_THAT(MakeDirectory(absl::StrCat(dir_, "/src")), IsOk());
  }
  // Serves `source`, in which "file" is there, and opens that by its handle
  // once the cache is deleted.
  void IsReachedAfterAWipe(const std::string &source) {
    world_.reset();
    std::string of_world = absl::StrCat(source, "_world");
    ASSERT_THAT(MakeDirectory(of_world), IsOk());
    ASSERT_OK_AND_ASSIGN(world_, WipeWorld::Create(of_world, source));
    ASSERT_OK_AND_ASSIGN(Handle handle, Handle::Of(world_->Mount("file")));
    ASSERT_THAT(world_->Restart(StopHow::kInOrder, /*wipe=*/true), IsOk());
    EXPECT_EQ(handle.OpenOn(world_->Mount()), 0);
  }

  std::string dir_;
  absl_nullable std::unique_ptr<WipeWorld> world_;
};

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Stopped, HandlesAfterWipeTest,
                         testing::Values(StopHow::kInOrder, StopHow::kKilled),
                         [](const testing::TestParamInfo<StopHow> &how) {
                           return std::string(how.param == StopHow::kKilled
                                                  ? "Killed"
                                                  : "InOrder");
                         });

// SOURCE's mount may map ids. xfs then tells nothing of an inode through it.
TEST_F(HandlesAfterWipeOfAnotherSourceTest, OnAnIdmappedMountFilesAreReached) {
  constexpr std::string_view kMap = "0 100000 1000\n";
  std::string mapped = absl::StrCat(dir_, "/mapped");
  ASSERT_THAT(MakeDirectory(mapped), IsOk());
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor tree,
        syscalls::open_tree(DirFd::kCwd, absl::StrCat(dir_, "/src"),
                            OPEN_TREE_CLONE));
    ASSERT_OK_AND_ASSIGN(FileDescriptor userns, UserNamespaceWithMap(kMap));
    ASSERT_THAT(IdmapDetachedMount(tree, userns), IsOk());
    ASSERT_THAT(syscalls::move_mount(tree, "", DirFd::kCwd, mapped,
                                     MOVE_MOUNT_F_EMPTY_PATH),
                IsOk());
  }
  absl::Cleanup unmount = [&] {
    world_.reset();
    EXPECT_THAT(BackingUmount2(mapped, 0), IsOk());
  };
  // By the owner that the mapping shows as root.
  ASSERT_THAT(WriteStringToFile(absl::StrCat(dir_, "/src/file"), "data"),
              IsOk());
  ASSERT_NO_FATAL_FAILURE(IsReachedAfterAWipe(mapped));
  EXPECT_THAT(world_->Stop(StopHow::kInOrder), IsOk());
}

// What the cache then has of a file that only a handle has led to: nothing if
// the file may be outside SOURCE, which cannot be if SOURCE is all of the
// filesystem.
TEST_F(HandlesAfterWipeOfAnotherSourceTest, OnlyBelowADirectoryIsAFileDoubted) {
  std::string whole = absl::StrCat(dir_, "/whole");
  ASSERT_THAT(MakeDirectory(whole), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string fstype, VariantFilesystem());
  ASSERT_THAT(BackingMount("/dev/vdc", whole, fstype.c_str(), 0, ""), IsOk());
  absl::Cleanup unmount = [&] {
    world_.reset();
    EXPECT_THAT(BackingUmount2(whole, 0), IsOk());
  };
  for (const auto &[source, doubted] :
       {std::pair(absl::StrCat(dir_, "/src"), true), std::pair(whole, false)}) {
    SCOPED_TRACE(source);
    ASSERT_THAT(WriteStringToFile(absl::StrCat(source, "/file"), "data"),
                IsOk());
    ASSERT_NO_FATAL_FAILURE(IsReachedAfterAWipe(source));
    ASSERT_THAT(world_->Stop(StopHow::kInOrder), IsOk());
    ASSERT_OK_AND_ASSIGN(
        sqlite3::Connection db,
        sqlite3::ConnectionFactory{.path = world_->CacheDb()}.Open());
    EXPECT_THAT(GetUnnamedRows(db), IsOkAndHolds(doubted));
    ASSERT_THAT(world_->WipeCache(), IsOk());
  }
}

// The cache is kept here, and the disk loses what it did not have yet.
class HandleAfterPowerLossTest : public FailingDiskTest {
 protected:
  void SetUp() override {
    FailingDiskTest::SetUp();
    if (HasFatalFailure()) return;
    ASSERT_OK_AND_ASSIGN(fstype_, VariantFilesystem());
    ASSERT_THAT(MountIt(), IsOk());
  }
  void TearDown() override {
    EXPECT_THAT(Unmount(), IsOk());
    FailingDiskTest::TearDown();
  }
  absl::Status MountIt() const { return Mount(fstype_, MountOptions(fstype_)); }

  std::string fstype_;
};

// dcfs deletes the row of a file whose last name goes. The power loss undoes
// the removal, so the file is back, with the inode it had: the backing's own
// handle opens it, and so does the one that a client got from dcfs.
TEST_F(HandleAfterPowerLossTest, AFileWhoseRemovalIsUndoneIsReached) {
  std::string dir = absl::StrCat(TestTmp(), "/power");
  ASSERT_THAT(MakeDirectory(dir), IsOk());
  std::string source = absl::StrCat(mount_point_, "/src");
  ASSERT_THAT(MakeDirectory(source), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<WipeWorld> world,
                       WipeWorld::Create(dir, source));
  ASSERT_THAT(WriteStringToFile(world->Mount("f"), "data"), IsOk());
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor disk,
        BackingOpenat(DirFd::kCwd, mount_point_, O_RDONLY | O_DIRECTORY));
    ASSERT_THAT(BackingSyncfs(disk), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(Handle by_dcfs, Handle::Of(world->Mount("f")));
  ASSERT_OK_AND_ASSIGN(Handle by_the_disk, Handle::Of(world->Source("f")));

  ASSERT_THAT(DropWrites(), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, world->Mount("f"), 0), IsOk());
  EXPECT_EQ(by_dcfs.OpenOn(world->Mount()), ESTALE) << "removed";
  ASSERT_THAT(world->Stop(StopHow::kKilled), IsOk());
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_THAT(Works(), IsOk());
  ASSERT_THAT(MountIt(), IsOk());
  ASSERT_THAT(world->StartDaemon(), IsOk());

  ASSERT_EQ(by_the_disk.OpenOn(mount_point_), 0) << "the removal is undone";
  EXPECT_EQ(by_dcfs.OpenOn(world->Mount()), 0);
  ASSERT_THAT(world->Stop(StopHow::kInOrder), IsOk());
}

}  // namespace
}  // namespace dcfs
