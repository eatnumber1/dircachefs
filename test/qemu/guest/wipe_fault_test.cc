// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a deleted cache loses of an fsync that failed (guest/wipe_test.cc has
// the other cases; dcfs/testonly/cache_facts.txt, H4 and H5). The source is an
// ext4 without a journal, which dcfs syncs object by object, on vdc, under a
// device-mapper device whose writes the test makes fail or be lost.

#include <fcntl.h>

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/forget_harness.h"
#include "test/qemu/guest/fsync_facts.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/wipe_world.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAre;

constexpr std::string_view kExt4 = "ext4";
constexpr size_t kPage = 4096;
constexpr mode_t kPermissionBits = 07777;

absl::Status WritePage(const FileDescriptor &file, char with) {
  std::string page(kPage, with);
  return BackingPwrite(file, page.data(), page.size(), 0).status();
}

std::string ModeOf(const std::string &path) {
  absl::StatusOr<struct stat> st =
      BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW);
  if (!st.ok()) return Result(st.status());
  return absl::StrFormat("%o", st->st_mode & kPermissionBits);
}

// What the fsync of an open for reading, made now, is told. (One for writing
// makes the file's row dirty, and a start then reads the file again.)
absl::StatusOr<std::string> FsyncOfANewOpen(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor file,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY));
  return Result(BackingFsync(file));
}

class WipeFaultTest : public FailingDiskTest {
 protected:
  // The daemon on vdc's file system, which is mounted.
  absl::StatusOr<std::unique_ptr<WipeWorld>> World(bool wipe) const {
    std::string dir = absl::StrCat(
        TestTmp(), "/",
        ::testing::UnitTest::GetInstance()->current_test_info()->name(),
        wipe ? "w" : "c");
    RETURN_IF_ERROR(MakeDirectory(dir));
    return WipeWorld::Create(dir, mount_point_);
  }

  // A sync point of the daemon's, from its begin to its end.
  static absl::Status SyncPointOf(const WipeWorld &world) {
    return RunCommand({"/test/data/testutil", "sync-point", world.Mount(), "--",
                       "/bin/true"});
  }

  // Everything the file system has not written yet, written: an ext4 without a
  // journal that loses its bitmaps alone is damaged.
  std::string SyncTheSource() const {
    absl::StatusOr<FileDescriptor> root =
        BackingOpenat(DirFd::kCwd, mount_point_, O_RDONLY | O_DIRECTORY);
    return Result(root.ok() ? BackingSyncfs(*root) : root.status());
  }

  // Stops the daemon in order, deletes the cache if `wipe`, and starts it
  // again: what the start said ("ok" or "EIO"). One that failed is made once
  // more, as whoever runs dcfs does; that one has to succeed.
  static absl::StatusOr<std::string> Restart(WipeWorld &world, bool wipe) {
    RETURN_IF_ERROR(world.Stop(StopHow::kInOrder));
    if (wipe) RETURN_IF_ERROR(world.WipeCache());
    absl::Status first = world.StartDaemon();
    if (first.ok()) return "ok";
    if (!absl::StrContains(absl::StrCat(first),
                           "the sync a fresh start owes")) {
      return first;
    }
    RETURN_IF_ERROR(world.StartDaemon());
    return "EIO";
  }

  // Overwrites the page of the file `path` and closes it, on a disk that will
  // fail that page's write. `name` is the file's in the source.
  absl::Status WriteWhatWillFail(const std::string &path,
                                 std::string_view name) {
    ASSIGN_OR_RETURN(FileDescriptor file,
                     BackingOpenat(DirFd::kCwd, path, O_RDWR | O_CREAT, 0600));
    RETURN_IF_ERROR(WritePage(file, 'a'));
    RETURN_IF_ERROR(BackingFsync(file));
    ASSIGN_OR_RETURN(DiskRange block,
                     BlockOf(absl::StrCat(mount_point_, "/", name)));
    RETURN_IF_ERROR(FailRange(block));
    return WritePage(file, 'b');
  }
};

// H5 (dirty.untold): a sync point of dcfs's met a failed write with no program
// there to tell. After a restart that keeps the cache the first program that
// asks is told, once; after one that deleted it none is: the file system tells
// the sync that a fresh cache's start owes, so that start fails, and the next
// one works. Natively, where the
// kernel's own writeback met the error, it is told.
TEST_F(WipeFaultTest, H5AnErrorNobodyWasToldOfGoesWithTheCache) {
  ASSERT_THAT(Mount(kExt4, ""), IsOk());
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor root,
        BackingOpenat(DirFd::kCwd, mount_point_, O_RDONLY | O_DIRECTORY));
    std::string path = absl::StrCat(mount_point_, "/native");
    ASSERT_THAT(WriteWhatWillFail(path, "native"), IsOk());
    EXPECT_EQ(Result(BackingSyncfs(root)), "EIO");
    ASSERT_THAT(Works(), IsOk());
    EXPECT_THAT(FsyncOfANewOpen(path), absl_testing::IsOkAndHolds("EIO"));
  }
  ASSERT_THAT(Unmount(), IsOk());
  absl::btree_map<bool, std::vector<std::string>> told;
  for (bool wipe : {false, true}) {
    ASSERT_THAT(Mount(kExt4, ""), IsOk());
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<WipeWorld> world, World(wipe));
    std::string name = absl::StrCat("f", wipe ? "w" : "c");
    ASSERT_THAT(WriteWhatWillFail(world->Mount(name), name), IsOk());
    ASSERT_THAT(SyncPointOf(*world), IsOk());
    ASSERT_THAT(Works(), IsOk());
    ASSERT_OK_AND_ASSIGN(std::string start, Restart(*world, wipe));
    told[wipe].push_back(absl::StrCat("the start: ", start));
    for (int i = 0; i < 2; ++i) {
      ASSERT_OK_AND_ASSIGN(std::string answer,
                           FsyncOfANewOpen(world->Mount(name)));
      told[wipe].push_back(absl::StrCat("an fsync: ", answer));
    }
    ASSERT_THAT(world->Stop(StopHow::kInOrder), IsOk());
    ASSERT_THAT(Unmount(), IsOk());
  }
  EXPECT_THAT(told[false],
              ElementsAre("the start: ok", "an fsync: EIO", "an fsync: ok"))
      << "the control";
  EXPECT_THAT(told[true],
              ElementsAre("the start: EIO", "an fsync: ok", "an fsync: ok"))
      << "the cache deleted";
}

// H4 (dirty.needs of 3, failed): an fsync told that a change did not reach the
// disk, and the kernel shows the change all the same. A cache that is kept
// remembers, and after a power loss asks the disk; one made anew after the
// failure records what the kernel shows as current (its first start is told of
// the failure by the sync it owes, and fails; the next is not), and after a
// power loss it still shows what the disk has not. A mode here: the kernel
// writes a file's inode once and does not try again, where the size of data
// that failed goes with the next write of the inode.
TEST_F(WipeFaultTest, H4AChangeThatNeverReachedTheDiskIsCurrentToANewCache) {
  // The inodes of a block are written together: the file's block is one that no
  // other inode's change writes (16 inodes of 256 bytes, on either side).
  constexpr int kNeighbours = 40;
  constexpr int kBefore = 20;
  // By wipe: the mode in the source and through the mount, after the power
  // loss.
  absl::btree_map<bool, std::pair<std::string, std::string>> modes;
  for (bool wipe : {false, true}) {
    ASSERT_THAT(Mount(kExt4, ""), IsOk());
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<WipeWorld> world, World(wipe));
    std::string name = absl::StrCat("mode", wipe ? "w" : "c");
    for (int i = 0; i < kNeighbours; ++i) {
      std::string other = absl::StrCat("n", wipe ? "w" : "c", i);
      ASSERT_THAT(
          WriteStringToFile(world->Mount(i == kBefore ? name : other), ""),
          IsOk());
    }
    ASSERT_THAT(BackingFchmodat(DirFd::kCwd, world->Mount(name), 0600, 0),
                IsOk());
    ASSERT_THAT(SyncPointOf(*world), IsOk());
    {
      ASSERT_OK_AND_ASSIGN(
          FileDescriptor file,
          BackingOpenat(DirFd::kCwd, world->Mount(name), O_RDWR));
      ASSERT_THAT(BackingFsync(file), IsOk());
      ASSERT_EQ(SyncTheSource(), "ok");
      ASSERT_THAT(FailWrites(), IsOk());
      ASSERT_THAT(BackingFchmodat(DirFd::kCwd, world->Mount(name), 0640, 0),
                  IsOk());
      EXPECT_EQ(Result(BackingFsync(file)), "EIO");
      ASSERT_THAT(Works(), IsOk());
    }
    EXPECT_THAT(Restart(*world, wipe),
                absl_testing::IsOkAndHolds(wipe ? "EIO" : "ok"));
    EXPECT_EQ(ModeOf(world->Mount(name)), "640") << "what the kernel shows";
    EXPECT_THAT(FsyncOfANewOpen(world->Mount(name)),
                absl_testing::IsOkAndHolds("ok"));
    ASSERT_THAT(SyncPointOf(*world), IsOk());
    ASSERT_THAT(world->Stop(StopHow::kInOrder), IsOk());
    // The power loss: what is not on the disk by now never is. (The syncfs is
    // told of the failure where no other was.)
    std::string synced = SyncTheSource();
    LOG(INFO) << "PIN H4 wipe=" << wipe
              << " syncfs before the power loss: " << synced;
    ASSERT_THAT(DropWrites(), IsOk());
    ASSERT_THAT(Unmount(), IsOk());
    ASSERT_THAT(Works(), IsOk());
    ASSERT_THAT(Mount(kExt4, ""), IsOk());
    ASSERT_THAT(world->StartDaemon(), IsOk());
    std::string through = ModeOf(world->Mount(name));
    LOG(INFO) << "PIN H4 wipe=" << wipe << " through dcfs " << through;
    modes[wipe] = {ModeOf(world->Source(name)), through};
    ASSERT_THAT(world->Stop(StopHow::kInOrder), IsOk());
    ASSERT_THAT(Unmount(), IsOk());
  }
  EXPECT_EQ(modes[false],
            std::make_pair(std::string("600"), std::string("600")))
      << "the control";
  EXPECT_EQ(modes[true], std::make_pair(std::string("600"), std::string("640")))
      << "the cache deleted";
}

}  // namespace
}  // namespace dcfs
