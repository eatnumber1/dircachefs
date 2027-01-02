// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a deleted cache loses of an fsync that failed (guest/wipe_test.cc has
// the other cases; dcfs/testonly/cache_facts.txt, H5), and what a cache made
// after a write that failed may not say after a power loss. The source is on
// a disk under a device-mapper device whose writes the test makes fail or be
// lost: an ext4 without a journal, which dcfs syncs object by object, or one of
// the others.

#include <fcntl.h>
#include <sys/stat.h>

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
#include "absl/strings/str_replace.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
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

// What the fsync of an open for reading, made now, is told. (One for writing
// makes the file's row dirty, and a start then reads the file again.)
absl::StatusOr<std::string> FsyncOfANewOpen(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor file,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY));
  return Result(BackingFsync(file));
}

class WipeFaultTest : public FailingDiskTest {
 protected:
  // The ext4 without a journal, unless the test names another.
  explicit WipeFaultTest(std::string disk = "sda")
      : FailingDiskTest(std::move(disk)) {}

  // The daemon on vdc's file system, which is mounted.
  absl::StatusOr<std::unique_ptr<WipeWorld>> World(bool wipe) const {
    // A parameterized test's name has a slash before its parameter's.
    std::string dir = absl::StrCat(
        TestTmp(), "/",
        absl::StrReplaceAll(
            ::testing::UnitTest::GetInstance()->current_test_info()->name(),
            {{"/", "_"}}),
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
    if (!absl::StrContains(absl::StrCat(first), "the sync the start owes")) {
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

// What of a change the kernel keeps showing though it will never be on the
// disk.
enum class Lost {
  // A chmod whose inode the kernel wrote in vain, once.
  kMode,
  // The second half page of a file, whose data failed: the size with it.
  kSize,
  // A new directory, whose commit failed: ext4's journal aborted, and nothing
  // has asked for it since.
  kDirectory,
};

// A source with a disk of its own, and the change that it loses.
struct LossySource {
  std::string_view disk;
  std::string_view fstype;
  std::string_view options;
  Lost lost;
  // What the kernel shows until the power loss, and the disk has after it.
  std::string_view shown;
  std::string_view on_disk;
  // Whether the filesystem, asked, tells a new cache of the failure
  // (BackingFilesystem::tells_of_failed_writes).
  bool tells;
};

class NewCachePowerLossTest
    : public WipeFaultTest,
      public testing::WithParamInterface<bedrock::NamedInput<LossySource>> {
 protected:
  NewCachePowerLossTest() : WipeFaultTest(std::string(GetParam().input.disk)) {}

  // Makes the change to `name` through the mount, and has the disk fail it.
  // The disk works again after it.
  void LoseTheChange(const WipeWorld &world, const std::string &name) {
    switch (GetParam().input.lost) {
      case Lost::kMode:
        LoseAMode(world, name);
        break;
      case Lost::kSize:
        LoseASize(world, name);
        break;
      case Lost::kDirectory:
        LoseADirectory(world, name);
        break;
    }
  }

  // An object's type, mode and size, or the errno of a look at it.
  static std::string LookAt(const std::string &path) {
    absl::StatusOr<struct stat> st =
        BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW);
    if (!st.ok()) return Result(st.status());
    if (S_ISDIR(st->st_mode)) return "a directory";
    return absl::StrFormat("%o, %d bytes", st->st_mode & kPermissionBits,
                           st->st_size);
  }

 private:
  void LoseAMode(const WipeWorld &world, const std::string &name) {
    // The inodes of a block are written together: the file's block is one that
    // no other inode's change writes (16 inodes of 256 bytes, on either side).
    constexpr int kNeighbours = 40;
    constexpr int kBefore = 20;
    for (int i = 0; i < kNeighbours; ++i) {
      std::string other = absl::StrCat("n", i, name);
      ASSERT_THAT(
          WriteStringToFile(world.Mount(i == kBefore ? name : other), ""),
          IsOk());
    }
    ASSERT_THAT(BackingFchmodat(DirFd::kCwd, world.Mount(name), 0600, 0),
                IsOk());
    ASSERT_THAT(SyncPointOf(world), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                         BackingOpenat(DirFd::kCwd, world.Mount(name), O_RDWR));
    ASSERT_THAT(BackingFsync(file), IsOk());
    ASSERT_EQ(SyncTheSource(), "ok");
    ASSERT_THAT(FailWrites(), IsOk());
    ASSERT_THAT(BackingFchmodat(DirFd::kCwd, world.Mount(name), 0640, 0),
                IsOk());
    EXPECT_EQ(Result(BackingFsync(file)), "EIO");
    ASSERT_THAT(Works(), IsOk());
  }

  void LoseASize(const WipeWorld &world, const std::string &name) {
    constexpr size_t kHalf = kPage / 2;
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor file,
        BackingOpenat(DirFd::kCwd, world.Mount(name), O_RDWR | O_CREAT, 0600));
    std::string half(kHalf, 'a');
    ASSERT_THAT(BackingPwrite(file, half.data(), half.size(), 0), IsOk());
    ASSERT_THAT(BackingFsync(file), IsOk());
    ASSERT_THAT(SyncPointOf(world), IsOk());
    ASSERT_EQ(SyncTheSource(), "ok");
    // The data alone: btrfs writes it elsewhere, and nothing else before the
    // hour of its commit interval.
    if (GetParam().input.fstype == "btrfs") {
      ASSERT_THAT(FailWrites(), IsOk());
    } else {
      ASSERT_OK_AND_ASSIGN(DiskRange block, BlockOf(world.Source(name)));
      ASSERT_THAT(FailRange(block), IsOk());
    }
    ASSERT_THAT(BackingPwrite(file, half.data(), half.size(), kHalf), IsOk());
    EXPECT_EQ(Result(BackingFsync(file)), "EIO");
    ASSERT_THAT(Works(), IsOk());
  }

  void LoseADirectory(const WipeWorld &world, const std::string &name) {
    ASSERT_THAT(SyncPointOf(world), IsOk());
    ASSERT_EQ(SyncTheSource(), "ok");
    ASSERT_THAT(BackingMkdirat(DirFd::kCwd, world.Mount(name), 0700), IsOk());
    ASSERT_THAT(FailWrites(), IsOk());
    EXPECT_EQ(SyncTheSource(), "EIO");
    ASSERT_THAT(Works(), IsOk());
  }
};

// A change did not reach the disk, and the kernel shows it all the same. A
// cache that is kept remembers, and after a power loss asks the disk. One made
// anew records what the kernel shows (the sync that its first start owes fails,
// the next one does not). If the filesystem tells of the failure, it asks for
// everything after the next boot (cache_state.made_on_boot); else it goes on
// showing what the disk has not (row F3151; docs/limitations.md).
// No proof: it is what four filesystems do with a write that fails. Tried:
// formal/writeback.tla has the rule, of what it says they do.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(NewCachePowerLossTest, ALostChangeIsNotCurrentToANewCache) {
  const LossySource &source = GetParam().input;
  for (bool wipe : {false, true}) {
    SCOPED_TRACE(wipe ? "the cache deleted" : "the control");
    ASSERT_THAT(Mount(source.fstype, source.options), IsOk());
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<WipeWorld> world, World(wipe));
    std::string name = absl::StrCat("lost", wipe ? "w" : "c");
    ASSERT_NO_FATAL_FAILURE(LoseTheChange(*world, name));
    EXPECT_THAT(Restart(*world, wipe),
                absl_testing::IsOkAndHolds(wipe ? "EIO" : "ok"));
    EXPECT_EQ(LookAt(world->Mount(name)), source.shown);
    // A sync point over the journal that aborted is for its own tests.
    if (source.lost != Lost::kDirectory) {
      EXPECT_THAT(FsyncOfANewOpen(world->Mount(name)),
                  absl_testing::IsOkAndHolds("ok"));
      ASSERT_THAT(SyncPointOf(*world), IsOk());
    }
    ASSERT_THAT(world->Stop(StopHow::kInOrder), IsOk());
    // The power loss: what is not on the disk by now never is. (The syncfs is
    // told of the failure where no other was.)
    std::string synced = SyncTheSource();
    LOG(INFO) << "PIN wipe=" << wipe
              << " syncfs before the power loss: " << synced;
    ASSERT_THAT(DropWrites(), IsOk());
    ASSERT_THAT(Unmount(), IsOk());
    ASSERT_THAT(Works(), IsOk());
    ASSERT_THAT(Mount(source.fstype, source.options), IsOk());
    ASSERT_THAT(world->StartDaemon(), IsOk());
    std::string through = LookAt(world->Mount(name));
    EXPECT_EQ(LookAt(world->Source(name)), source.on_disk);
    EXPECT_EQ(through, wipe && !source.tells ? source.shown : source.on_disk)
        << "through dcfs";
    ASSERT_THAT(world->Stop(StopHow::kInOrder), IsOk());
    ASSERT_THAT(Unmount(), IsOk());
  }
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Sources, NewCachePowerLossTest,
    testing::Values(
        bedrock::NamedInput<LossySource>{"Ext4WithoutAJournal",
                                         {.disk = "sda",
                                          .fstype = "ext4",
                                          .options = "",
                                          .lost = Lost::kMode,
                                          .shown = "640, 0 bytes",
                                          .on_disk = "600, 0 bytes",
                                          .tells = true}},
        bedrock::NamedInput<LossySource>{"Xfs",
                                         {.disk = "sdb",
                                          .fstype = "xfs",
                                          .options = "",
                                          .lost = Lost::kSize,
                                          .shown = "600, 4096 bytes",
                                          .on_disk = "600, 2048 bytes",
                                          .tells = false}},
        bedrock::NamedInput<LossySource>{"Btrfs",
                                         {.disk = "sdc",
                                          .fstype = "btrfs",
                                          .options = "commit=3600",
                                          .lost = Lost::kSize,
                                          .shown = "600, 4096 bytes",
                                          .on_disk = "600, 2048 bytes",
                                          .tells = false}},
        bedrock::NamedInput<LossySource>{"Ext4WhoseJournalAborted",
                                         {.disk = "sdd",
                                          .fstype = "ext4",
                                          .options = "",
                                          .lost = Lost::kDirectory,
                                          .shown = "a directory",
                                          .on_disk = "ENOENT",
                                          .tells = true}}),
    bedrock::CaseName());

}  // namespace
}  // namespace dcfs
