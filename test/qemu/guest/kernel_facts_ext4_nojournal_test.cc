// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An ext4 without a journal
// (docs/plan/notes/fsync-without-spinups-2026-12-23.md, "No journal"): there is
// no jbd2, so no abort and no handle whose start can fail, and the fsync of a
// directory writes the directory's own buffers and inode and flushes
// (fs/ext4/fsync.c:ext4_fsync_nojournal, v6.18: generic_buffers_fsync_noflush,
// then the flush), not the journal. What it makes durable of the objects in it,
// a power cut shows (dm-flakey's drop_writes, FailingDiskTest::DropWrites); and
// what a failed write is reported by is found by failing the disk's writes.
// Citations are Linux v6.18.
//
// vdc is the test's own ext4, made with -O ^has_journal, under a
// device-mapper device.

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/fsync_facts.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::AnyOf;
using ::testing::ElementsAre;

// 0xEF53, little-endian, at s_magic: 56 bytes into the superblock, which
// starts 1024 bytes in; s_feature_compat is at 92, and EXT4_FEATURE_COMPAT_
// HAS_JOURNAL (0x4) in it.
constexpr off_t kSuperblock = 1024;
constexpr off_t kMagicOffset = kSuperblock + 56;
constexpr off_t kFeatureCompatOffset = kSuperblock + 92;
constexpr std::string_view kExt4Magic("\x53\xEF", 2);
constexpr uint32_t kHasJournal = 0x4;
constexpr size_t kBlock = 4096;
constexpr mode_t kFileMode = 0644;
// The four directories of the cut test, by what is fsynced in them.
constexpr std::array<std::string_view, 4> kDirectories = {"by_file", "by_dir",
                                                          "by_both", "by_none"};

class Ext4NoJournalFactsTest : public FailingDiskTest {
 protected:
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(FailingDiskTest::SetUp());
    ASSERT_OK_AND_ASSIGN(FileDescriptor vdc,
                         BackingOpenat(DirFd::kCwd, "/dev/vdc", O_RDONLY));
    std::string magic(kExt4Magic.size(), '\0');
    ASSERT_OK_AND_ASSIGN(
        size_t n, BackingPread(vdc, magic.data(), magic.size(), kMagicOffset));
    ASSERT_EQ(n, magic.size());
    ASSERT_EQ(magic, kExt4Magic);
    // The superblock is little-endian, as every architecture we build for.
    uint32_t features = 0;
    ASSERT_OK_AND_ASSIGN(n, BackingPread(vdc, &features, sizeof(features),
                                         kFeatureCompatOffset));
    ASSERT_EQ(n, sizeof(features));
    ASSERT_EQ(features & kHasJournal, 0u) << "vdc has a journal";
  }

  std::string In(std::string_view name) const {
    return absl::StrCat(mount_point_, "/", name);
  }
};

// What the disk holds of `path` after the cut: "ok, N bytes" or an errno.
std::string Found(const std::string &path) {
  absl::StatusOr<struct stat> st = syscalls::stat(path);
  if (!st.ok()) return Result(st.status());
  absl::StatusOr<std::string> data = ReadFileToString(path);
  if (!data.ok()) return absl::StrCat("stat ok, read ", Result(data.status()));
  return absl::StrCat("ok, ", data->size(), " bytes");
}

// Inodes to a block of the inode table, at most: 4 KiB blocks, 256-byte inodes.
constexpr ino_t kInodesPerBlock = 16;
constexpr size_t kLongTarget = 100;  // Not in the inode: 60 bytes are.

ino_t TableBlock(const std::string &path) {
  absl::StatusOr<struct stat> st = syscalls::stat(path);
  EXPECT_THAT(st, IsOk());
  return st.ok() ? (st->st_ino - 1) / kInodesPerBlock : 0;
}

// Makes in `dir` a directory, `in`, a symlink too long for its inode, `link`,
// and empty files, the last of them, `far`, with an inode in another block of
// the table than `dir`'s.
void MakeObjectsIn(const std::string &dir) {
  ASSERT_THAT(Mkdir(absl::StrCat(dir, "/in")), IsOk());
  ASSERT_THAT(syscalls::symlink(std::string(kLongTarget, 't'),
                                absl::StrCat(dir, "/link")),
              IsOk());
  for (ino_t i = 0; i < kInodesPerBlock; ++i) {
    ASSERT_THAT(BackingMknodat(DirFd::kCwd, absl::StrCat(dir, "/near", i),
                               S_IFREG | kFileMode, 0),
                IsOk());
  }
  std::string far = absl::StrCat(dir, "/far");
  ASSERT_THAT(BackingMknodat(DirFd::kCwd, far, S_IFREG | kFileMode, 0), IsOk());
  ASSERT_NE(TableBlock(far), TableBlock(dir));
}

// What the disk holds of what MakeObjectsIn made.
std::string FoundObjects(const std::string &dir) {
  auto word = [](bool there) -> std::string_view {
    return there ? "ok" : "lost";
  };
  absl::StatusOr<std::string> target =
      syscalls::readlink(absl::StrCat(dir, "/link"));
  return absl::StrCat(
      "in ", word(ListDirectory(absl::StrCat(dir, "/in")).ok()), ", link ",
      word(target.ok() && *target == std::string(kLongTarget, 't')), ", far ",
      word(syscalls::stat(absl::StrCat(dir, "/far")).ok()));
}

TEST_F(Ext4NoJournalFactsTest, WhatFsyncOfAFileAndOfItsDirectoryKeepOverACut) {
  std::vector<std::string> found;
  ASSERT_THAT(Mount("ext4", ""), IsOk());
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor root,
        BackingOpenat(DirFd::kCwd, mount_point_, O_RDONLY | O_DIRECTORY));
    for (std::string_view dir : kDirectories) {
      ASSERT_THAT(Mkdir(In(dir)), IsOk());
    }
    ASSERT_EQ(Result(BackingSyncfs(root)), "ok");
    std::string data(kBlock, 'x');
    std::vector<FileDescriptor> kept;
    for (std::string_view dir : kDirectories) {
      std::string path = In(absl::StrCat(dir, "/f"));
      ASSERT_OK_AND_ASSIGN(
          FileDescriptor fd,
          syscalls::open(path, O_WRONLY | O_CREAT | O_EXCL, kFileMode));
      ASSERT_THAT(BackingWrite(fd, data.data(), data.size()),
                  absl_testing::IsOkAndHolds(data.size()));
      kept.push_back(std::move(fd));
    }
    ASSERT_OK_AND_ASSIGN(FileDescriptor by_dir_dir,
                         BackingOpenat(DirFd::kCwd, In("by_dir"), O_RDONLY));
    ASSERT_OK_AND_ASSIGN(FileDescriptor by_both_dir,
                         BackingOpenat(DirFd::kCwd, In("by_both"), O_RDONLY));
    ASSERT_NO_FATAL_FAILURE(MakeObjectsIn(In("by_both")));
    ASSERT_EQ(Result(BackingFsync(kept[0])), "ok");
    ASSERT_EQ(Result(BackingFsync(kept[2])), "ok");
    ASSERT_EQ(Result(BackingFsync(by_both_dir)), "ok");
    for (std::string_view own : {"by_both/in", "by_both/far"}) {
      ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                           BackingOpenat(DirFd::kCwd, In(own), O_RDONLY));
      ASSERT_EQ(Result(BackingFsync(fd)), "ok") << own;
    }
    // Last, and what it holds made after the others' fsyncs, which could have
    // written a block of the inode table that it shares.
    ASSERT_NO_FATAL_FAILURE(MakeObjectsIn(In("by_dir")));
    ASSERT_EQ(Result(BackingFsync(by_dir_dir)), "ok");
    ASSERT_THAT(DropWrites(), IsOk());
  }
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_THAT(Works(), IsOk());
  ASSERT_THAT(Mount("ext4", ""), IsOk());
  found.reserve(kDirectories.size() + 2);
  for (std::string_view dir : kDirectories) {
    found.push_back(
        absl::StrCat(dir, ": ", Found(In(absl::StrCat(dir, "/f")))));
  }
  for (std::string_view dir : {"by_dir", "by_both"}) {
    found.push_back(absl::StrCat(dir, ": ", FoundObjects(In(dir))));
  }
  ASSERT_THAT(Unmount(), IsOk());
  // The file's fsync made its name durable too (ext4_fsync_nojournal syncs the
  // parent, fs/ext4/fsync.c:ext4_sync_parent), the directory's fsync the file's
  // name, and its inode if that is in the block of the inode table with the
  // directory's own, but not its data, and with neither the name is not on the
  // disk. Of the other objects made in it the directory's fsync keeps the names
  // alone; their own keep them. (A symlink has none.)
  EXPECT_THAT(found,
              ElementsAre("by_file: ok, 4096 bytes", "by_dir: ok, 0 bytes",
                          "by_both: ok, 4096 bytes", "by_none: ENOENT",
                          "by_dir: in lost, link lost, far lost",
                          "by_both: in ok, link lost, far ok"));
}

// A write that fails is reported once to each open file description that
// fsyncs, and once to syncfs; nothing stops the filesystem, and the next
// change goes through (no journal that could abort).
TEST_F(Ext4NoJournalFactsTest, AFailedWriteIsReportedOncePerDescription) {
  std::vector<std::string> steps;
  ASSERT_THAT(Mount("ext4", ""), IsOk());
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor root,
        BackingOpenat(DirFd::kCwd, mount_point_, O_RDONLY | O_DIRECTORY));
    ASSERT_THAT(Mkdir(In("d")), IsOk());
    ASSERT_EQ(Result(BackingSyncfs(root)), "ok");
    ASSERT_OK_AND_ASSIGN(FileDescriptor dir,
                         BackingOpenat(DirFd::kCwd, In("d"), O_RDONLY));
    ASSERT_OK_AND_ASSIGN(FileDescriptor other,
                         BackingOpenat(DirFd::kCwd, In("d"), O_RDONLY));
    ASSERT_THAT(WriteFile(In("d/f"), "x"), IsOk());
    ASSERT_THAT(FailWrites(), IsOk());
    auto step = [&](std::string_view what, const absl::Status &status) {
      steps.push_back(absl::StrCat(what, ": ", Result(status)));
    };
    step("fsync of the directory", BackingFsync(dir));
    ASSERT_THAT(Works(), IsOk());
    step("fsync of the directory again", BackingFsync(dir));
    step("fsync by another description", BackingFsync(other));
    step("syncfs", BackingSyncfs(root));
    step("syncfs again", BackingSyncfs(root));
    step("mkdir", Mkdir(In("d/next")));
    step("fsync of the directory after the mkdir", BackingFsync(dir));
  }
  ASSERT_THAT(Unmount(), IsOk());
  // Whether another description's fsync and the syncfs are told as well is
  // not settled: the 6.12 and 6.18 runs differ from run to run (5 runs each),
  // since ext4 also records the error from a kworker's async write-back
  // (fs/ext4/super.c:ext4_check_bdev_write_error, "Error while async write
  // back metadata"), so only the first fsync's EIO is asserted.
  EXPECT_THAT(steps, ElementsAre("fsync of the directory: EIO",
                                 "fsync of the directory again: ok",
                                 AnyOf("fsync by another description: EIO",
                                       "fsync by another description: ok"),
                                 AnyOf("syncfs: EIO", "syncfs: ok"),
                                 "syncfs again: ok", "mkdir: ok",
                                 "fsync of the directory after the mkdir: ok"));
}

}  // namespace
}  // namespace dcfs
