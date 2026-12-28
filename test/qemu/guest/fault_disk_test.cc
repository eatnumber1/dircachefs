// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// FaultDisk (guest/fault_disk.h) does to a disk, and to a filesystem on it,
// what each of its modes says. One that injected nothing would let every test
// of a failure pass.
#include "test/qemu/guest/fault_disk.h"

#include <fcntl.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/reclaim.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Not;

// What an O_DIRECT request of the disk is a multiple of, in memory too.
constexpr size_t kBlockBytes = 4096;

struct alignas(kBlockBytes) Block {
  std::array<char, kBlockBytes> bytes;
};

class FaultDiskTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(disk_,
                         FaultDisk::Wrap("faultdisk", "/dev/dcfs-scsi/sdc"));
    ASSERT_THAT(Fill('a'), IsOk());
    ASSERT_THAT(First(), IsOkAndHolds('a'));
  }

  // Writes a block of `letter`, past the page cache.
  absl::Status Fill(char letter) {
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     syscalls::open(disk_->Path(), O_WRONLY | O_DIRECT));
    Block block = {};
    block.bytes.fill(letter);
    return BackingPwrite(fd, block.bytes.data(), kBlockBytes, 0).status();
  }

  // The first letter of the block that the disk has.
  absl::StatusOr<char> First() {
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     syscalls::open(disk_->Path(), O_RDONLY | O_DIRECT));
    Block block = {};
    RETURN_IF_ERROR(
        BackingPread(fd, block.bytes.data(), kBlockBytes, 0).status());
    return block.bytes.front();
  }

  std::unique_ptr<FaultDisk> absl_nullable disk_;
};

TEST_F(FaultDiskTest, ADroppedWriteSucceedsAndIsLost) {
  ASSERT_THAT(disk_->DropWrites(), IsOk());
  EXPECT_THAT(Fill('b'), IsOk());
  EXPECT_THAT(First(), IsOkAndHolds('a'));

  ASSERT_THAT(disk_->Heal(), IsOk());
  EXPECT_THAT(First(), IsOkAndHolds('a'));
  EXPECT_THAT(Fill('c'), IsOk());
  EXPECT_THAT(First(), IsOkAndHolds('c'));
}

TEST_F(FaultDiskTest, AWriteFailsAndAReadWorksWithErrorWrites) {
  ASSERT_THAT(disk_->ErrorWrites(), IsOk());
  EXPECT_EQ(StatusToErrno(Fill('b')), EIO);
  EXPECT_THAT(First(), IsOkAndHolds('a'));

  ASSERT_THAT(disk_->Heal(), IsOk());
  EXPECT_THAT(First(), IsOkAndHolds('a'));
  EXPECT_THAT(Fill('c'), IsOk());
  EXPECT_THAT(First(), IsOkAndHolds('c'));
}

TEST_F(FaultDiskTest, AReadFailsAndAWriteReachesTheDiskWithErrorReads) {
  ASSERT_THAT(disk_->ErrorReads(), IsOk());
  EXPECT_EQ(StatusToErrno(First().status()), EIO);
  EXPECT_THAT(Fill('b'), IsOk());

  ASSERT_THAT(disk_->Heal(), IsOk());
  EXPECT_THAT(First(), IsOkAndHolds('b'));
}

TEST_F(FaultDiskTest, BothFailWithErrorReadsAndWrites) {
  ASSERT_THAT(disk_->ErrorReadsAndWrites(), IsOk());
  EXPECT_EQ(StatusToErrno(First().status()), EIO);
  EXPECT_EQ(StatusToErrno(Fill('b')), EIO);

  ASSERT_THAT(disk_->Heal(), IsOk());
  EXPECT_THAT(First(), IsOkAndHolds('a'));
}

TEST_F(FaultDiskTest, ADeadDiskFailsBothAndKeepsWhatItHad) {
  ASSERT_THAT(disk_->Kill(), IsOk());
  EXPECT_EQ(StatusToErrno(First().status()), EIO);
  EXPECT_EQ(StatusToErrno(Fill('b')), EIO);

  ASSERT_THAT(disk_->Heal(), IsOk());
  EXPECT_THAT(First(), IsOkAndHolds('a'));
}

// An ext4 filesystem on a wrapped disk, mounted, with one file synced.
class FaultyFilesystemTest : public ::testing::Test {
 protected:
  static constexpr char kMnt[] = "/mnt/fault";
  static constexpr std::string_view kFile = "/mnt/fault/synced";

  static void SetUpTestSuite() { ASSERT_THAT(MakeDirectory(kMnt), IsOk()); }

  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(disk_,
                         FaultDisk::Wrap("faultfs", "/dev/dcfs-scsi/sdd"));
    ASSERT_THAT(Mount(), IsOk());
    ASSERT_THAT(WriteFile(kFile, "one"), IsOk());
    ASSERT_THAT(Sync(), IsOk());
  }

  void TearDown() override {
    EXPECT_THAT(BackingUmount2(kMnt, 0), IsOk());
    // Each read below must reach the disk because it was told to, not because
    // the kernel took memory back.
    EXPECT_THAT(NothingReclaimed(), IsOk());
  }

  absl::Status Mount() const {
    return BackingMount(disk_->Path().c_str(), kMnt, "ext4", 0, nullptr);
  }

  absl::Status HealAndMountAgain() {
    RETURN_IF_ERROR(BackingUmount2(kMnt, 0));
    RETURN_IF_ERROR(disk_->Heal());
    return Mount();
  }

  static absl::Status Sync() {
    ASSIGN_OR_RETURN(FileDescriptor root,
                     BackingOpenat(DirFd::kCwd, kMnt, O_RDONLY | O_DIRECTORY));
    return BackingSyncfs(root);
  }

  // A read that the disk has to answer fails, and works on the healed disk.
  void ExpectReadsFailUntilHealed() {
    ASSERT_THAT(DropKernelCaches(), IsOk());
    EXPECT_EQ(StatusToErrno(ReadFileToString(kFile).status()), EIO);
    ASSERT_THAT(disk_->Heal(), IsOk());
    EXPECT_THAT(ReadFileToString(kFile), IsOkAndHolds("one"));
  }

  std::unique_ptr<FaultDisk> absl_nullable disk_;
};

TEST_F(FaultyFilesystemTest, ErrorWritesFailAnFsyncAndThenTheFilesystem) {
  ASSERT_THAT(disk_->ErrorWrites(), IsOk());
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor file,
        BackingOpenat(DirFd::kCwd, absl::StrCat(kMnt, "/unsynced"),
                      O_WRONLY | O_CREAT, 0600));
    ASSERT_THAT(BackingPwrite(file, "two", 3, 0), IsOkAndHolds(3));
    EXPECT_THAT(BackingFsync(file), Not(IsOk()));
  }
  // The journal's commit of the creation met the error: ext4 takes no change
  // from then on, whatever the mount's errors= says.
  LogIfFailed(Sync(), "nothing: the creation below says what it did");
  EXPECT_THAT(WriteFile(absl::StrCat(kMnt, "/after")), Not(IsOk()));

  ASSERT_THAT(HealAndMountAgain(), IsOk());
  EXPECT_THAT(ReadFileToString(kFile), IsOkAndHolds("one"));
  EXPECT_THAT(WriteFile(kFile, "three"), IsOk());
  EXPECT_THAT(Sync(), IsOk());
  EXPECT_THAT(ReadFileToString(kFile), IsOkAndHolds("three"));
}

TEST_F(FaultyFilesystemTest, DroppedWritesSyncAndAreGoneAfterARemount) {
  std::string dropped = absl::StrCat(kMnt, "/dropped");
  ASSERT_THAT(disk_->DropWrites(), IsOk());
  EXPECT_THAT(WriteFile(dropped, "lost"), IsOk());
  EXPECT_THAT(Sync(), IsOk());

  ASSERT_THAT(HealAndMountAgain(), IsOk());
  EXPECT_EQ(StatusToErrno(ReadFileToString(dropped).status()), ENOENT);
  EXPECT_THAT(ReadFileToString(kFile), IsOkAndHolds("one"));
}

TEST_F(FaultyFilesystemTest, ErrorReadsFailARead) {
  ASSERT_THAT(disk_->ErrorReads(), IsOk());
  ExpectReadsFailUntilHealed();
}

TEST_F(FaultyFilesystemTest, ErrorReadsAndWritesFailARead) {
  ASSERT_THAT(disk_->ErrorReadsAndWrites(), IsOk());
  ExpectReadsFailUntilHealed();
}

TEST_F(FaultyFilesystemTest, ADeadDiskFailsARead) {
  ASSERT_THAT(disk_->Kill(), IsOk());
  ExpectReadsFailUntilHealed();
}

}  // namespace
}  // namespace dcfs
