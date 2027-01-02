// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The second mount of an idmapped xfs, and what RecordByNumber answers of xfs
// when it cannot ask.
#include "dcfs/unmapped_mount.h"

#include <asm-generic/errno.h>
#include <fcntl.h>
#include <linux/magic.h>
#include <linux/mount.h>
#include <linux/stat.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cerrno>
#include <cstdint>
#include <random>
#include <string>
#include <utility>

#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/cache_fs_regime.h"
#include "dcfs/context.h"
#include "dcfs/handle_identity.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/own_request.h"
#include "fusewire/proc_dir.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

constexpr mode_t kDirMode = 0700;

class UnmappedMountTest : public testing::Test {
 protected:
  void SetUp() override {
    mount_point_ = absl::StrCat(testing::TempDir(), "/xfs");
    ASSERT_THAT(BackingMkdirat(DirFd::kCwd, mount_point_, kDirMode), IsOk());
    ASSERT_THAT(BackingMount("/dev/dcfs-scsi/sdb", mount_point_, "xfs", 0, ""),
                IsOk());
    ASSERT_OK_AND_ASSIGN(proc_, ProcDir::Open());
  }
  void TearDown() override {
    if (mounted_) EXPECT_THAT(BackingUmount2(mount_point_, 0), IsOk());
    EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, mount_point_, AT_REMOVEDIR),
                IsOk());
  }
  absl::StatusOr<FileDescriptor> Root(int flags = O_RDONLY) const {
    return BackingOpenat(DirFd::kCwd, mount_point_, flags | O_DIRECTORY);
  }
  static absl::StatusOr<uint64_t> InoOf(const FileDescriptor &fd) {
    ASSIGN_OR_RETURN(struct statx stx,
                     BackingStatx(fd, "", AT_EMPTY_PATH, STATX_INO));
    return stx.stx_ino;
  }

  std::string mount_point_;
  bool mounted_ = true;
  ProcDir proc_;
};

// The mount is of the same filesystem, and nothing can be written through it.
void ExpectUnmappedOf(const ProcDir &proc, const FileDescriptor &root,
                      uint64_t ino) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor unmapped,
                       OpenUnmapped(proc, root, MountFor::kReading));
  ASSERT_OK_AND_ASSIGN(struct statx stx,
                       BackingStatx(unmapped, "", AT_EMPTY_PATH, STATX_INO));
  EXPECT_EQ(stx.stx_ino, ino);
  EXPECT_EQ(
      StatusToErrno(
          BackingOpenat(unmapped, "f", O_CREAT | O_RDWR, S_IRUSR).status()),
      EROFS);
}

TEST_F(UnmappedMountTest, TheSameFilesystemIsOpened) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, Root());
  ASSERT_OK_AND_ASSIGN(uint64_t ino, InoOf(root));
  ExpectUnmappedOf(proc_, root, ino);
}

// For what has to write, whatever the mount that it was found by maps.
// No proof: none tried, as the kernel answers whether the mount takes a write.
TEST_F(UnmappedMountTest, OneForWritingCanBeWritten) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, Root());
  ASSERT_OK_AND_ASSIGN(FileDescriptor unmapped,
                       OpenUnmapped(proc_, root, MountFor::kWriting));
  EXPECT_THAT(BackingOpenat(unmapped, ".", O_TMPFILE | O_RDWR, S_IRUSR),
              IsOk());
}

// The kernel refuses a second mount that could write (EBUSY).
TEST_F(UnmappedMountTest, AFilesystemMountedReadOnlyIsOpenedToo) {
  ASSERT_THAT(BackingUmount2(mount_point_, 0), IsOk());
  // One that no test mounts otherwise: the kernel may end a mount after the
  // umount(2) of it returned, and refuses the other kind until then.
  ASSERT_THAT(
      BackingMount("/dev/dcfs-scsi/sdc", mount_point_, "xfs", MS_RDONLY, ""),
      IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, Root());
  ASSERT_OK_AND_ASSIGN(uint64_t ino, InoOf(root));
  ExpectUnmappedOf(proc_, root, ino);
}

// What gives no answer to the question whether a write has failed is told
// apart from what says that one has (AskForFailedWrites).
// No proof: none tried, as it is what the kernel has in /sys for each of them.
TEST_F(UnmappedMountTest, WhatCannotSayThatAWriteFailedIsNotSaidToHave) {
  BackingFilesystem ext4;
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor root,
      BackingOpenat(DirFd::kCwd, testing::TempDir(), O_RDONLY | O_DIRECTORY));
  AskHowToSync(EXT4_SUPER_MAGIC, root, ext4);
  EXPECT_TRUE(ext4.tells_of_failed_writes);
  EXPECT_THAT(AskForFailedWrites(ext4, root, /*writable=*/false), IsOk());

  ASSERT_OK_AND_ASSIGN(FileDescriptor xfs, Root());
  EXPECT_EQ(StatusToErrno(AskForFailedWrites(ext4, xfs, /*writable=*/false)),
            ENOENT);
  EXPECT_EQ(StatusToErrno(AskForFailedWrites(ext4, FileDescriptor(),
                                             /*writable=*/false)),
            EBADF);
  // The ext2 driver has ext4's number, and refuses its ioctl as xfs does.
  BackingFilesystem ext2;
  AskHowToSync(EXT4_SUPER_MAGIC, xfs, ext2);
  EXPECT_FALSE(ext2.tells_of_failed_writes);

  ASSERT_THAT(BackingMount("none", "/sys/dev/block", "tmpfs", 0, ""), IsOk());
  EXPECT_EQ(StatusToErrno(AskForFailedWrites(ext4, root, /*writable=*/false)),
            ENOENT);
  EXPECT_EQ(StatusToErrno(ReadCacheFsFacts(root).status()), ENOENT);
  EXPECT_THAT(BackingUmount2("/sys/dev/block", 0), IsOk());
}

// dcfs holds a detached mount, which mountinfo does not list.
TEST_F(UnmappedMountTest, AFilesystemThatNoMountIsListedOfIsAnError) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor clone,
      syscalls::open_tree(DirFd::kCwd, mount_point_, OPEN_TREE_CLONE));
  ASSERT_THAT(BackingUmount2(mount_point_, 0), IsOk());
  mounted_ = false;
  EXPECT_THAT(OpenUnmapped(proc_, clone, MountFor::kReading),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("no mount of SOURCE's filesystem")));
}

TEST_F(UnmappedMountTest, WhatCannotBeReadIsAnError) {
  EXPECT_EQ(
      StatusToErrno(
          OpenUnmapped(proc_, FileDescriptor(), MountFor::kReading).status()),
      EBADF);
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, Root());
  EXPECT_EQ(
      StatusToErrno(OpenUnmapped(ProcDir(), root, MountFor::kReading).status()),
      EBADF);
}

// A started cache over that xfs.
class ObjectByNumberOnXfsTest : public UnmappedMountTest {
 protected:
  void SetUp() override {
    UnmappedMountTest::SetUp();
    if (HasFatalFailure()) return;
    ASSERT_OK_AND_ASSIGN(db_,
                         sqlite3::ConnectionFactory{.path = ":memory:"}.Open());
    ASSERT_OK_AND_ASSIGN(FileDescriptor source, Root());
    ASSERT_OK_AND_ASSIGN(RootIdentity root, ProbeRoot(ctx_, request_, source));
    ASSERT_THAT(Migrate(db_, root), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor no_atime, Root());
    ctx_.mounts.SetNoAtime(std::move(no_atime), /*id_map=*/"");
    ASSERT_THAT(Startup(ctx_, request_, std::move(source), "boot", 7), IsOk());
    ASSERT_THAT(
        BackingMkdirat(DirFd::kCwd, absl::StrCat(mount_point_, "/d"), kDirMode),
        IsOk());
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor d,
        BackingOpenat(DirFd::kCwd, absl::StrCat(mount_point_, "/d"),
                      O_RDONLY | O_DIRECTORY));
    ASSERT_OK_AND_ASSIGN(ino_, InoOf(d));
  }
  void TearDown() override {
    ctx_.mounts = MountFds();
    EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, absl::StrCat(mount_point_, "/d"),
                                AT_REMOVEDIR),
                IsOk());
    UnmappedMountTest::TearDown();
  }
  absl::Status Record(const ProcDir &proc, uint64_t ino) {
    return RecordByNumber(ctx_, request_, proc,
                          static_cast<InodeId>(kDerivedNodeidBase + ino));
  }

  sqlite3::Connection db_;
  MountFds mounts_;
  absl::BitGen bitgen_{std::seed_seq{14, 5}};
  Context ctx_{.db = db_, .mounts = mounts_, .rng = bitgen_};
  // What a test passes to the functions that it calls itself.
  OwnRequest request_;
  uint64_t ino_ = 0;
};

TEST_F(ObjectByNumberOnXfsTest, ANumberThatNoObjectHasIsStale) {
  ASSERT_THAT(Record(proc_, ino_), IsOk());
  // The next inode of the same chunk, one past the disk's end, and one that
  // was removed just now, which xfs still has in memory.
  constexpr uint64_t kNoInode = uint64_t{1} << 60;
  std::string gone = absl::StrCat(mount_point_, "/gone");
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, gone, kDirMode), IsOk());
  ASSERT_OK_AND_ASSIGN(struct statx stx,
                       BackingStatx(DirFd::kCwd, gone, 0, STATX_INO));
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, gone, AT_REMOVEDIR), IsOk());
  for (uint64_t ino : {ino_ + 1, kNoInode, uint64_t{stx.stx_ino}}) {
    SCOPED_TRACE(ino);
    EXPECT_EQ(StatusToErrno(Record(proc_, ino)), ESTALE);
  }
}

// Not ESTALE, which would have an NFS client drop its handle.
TEST_F(ObjectByNumberOnXfsTest, WhenXfsCannotBeAskedItIsAnotherError) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor again, Root());
  ctx_.mounts.SetNoAtime(std::move(again), "0 100000 1000\n");
  EXPECT_EQ(StatusToErrno(Record(ProcDir(), ino_)), EBADF);
  ASSERT_THAT(Record(proc_, ino_), IsOk());
  EXPECT_TRUE(ctx_.mounts.unmapped().has_value());

  ASSERT_THAT(
      DeleteInode(ctx_, static_cast<InodeId>(kDerivedNodeidBase + ino_)),
      IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor path_only, Root(O_PATH));
  ctx_.mounts.SetUnmapped(std::move(path_only));
  EXPECT_EQ(StatusToErrno(Record(proc_, ino_)), EBADF);
}

}  // namespace
}  // namespace dcfs
