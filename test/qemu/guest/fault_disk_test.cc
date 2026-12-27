// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// FaultDisk (guest/fault_disk.h) does to a disk what each of its modes says.
// One that injected nothing would let every test of a failure pass.
#include "test/qemu/guest/fault_disk.h"

#include <fcntl.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <memory>
#include <string>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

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

TEST_F(FaultDiskTest, ADeadDiskFailsBothAndKeepsWhatItHad) {
  ASSERT_THAT(disk_->Kill(), IsOk());
  EXPECT_EQ(StatusToErrno(First().status()), EIO);
  EXPECT_EQ(StatusToErrno(Fill('b')), EIO);

  ASSERT_THAT(disk_->Heal(), IsOk());
  EXPECT_THAT(First(), IsOkAndHolds('a'));
}

}  // namespace
}  // namespace dcfs
