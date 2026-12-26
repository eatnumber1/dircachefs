// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The xfs a guest test is given has the features dcfs's xfs tests need:
// exchange-range and parent pointers, which xfsprogs 6.13 of trixie does not
// make by default (the options of xfs_mkfs_options.bzl, which the runner
// formats the disk with). The superblock's sb_features_incompat says which
// features the file system has.
#include <fcntl.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

// fs/xfs/libxfs/xfs_format.h (Linux v6.18), struct xfs_dsb: sb_magicnum is the
// first four bytes (XFS_SB_MAGIC, "XFSB"), sb_features_incompat is a big
// endian 32 bit word at byte 216 (the fields before it add up to that:
// sb_features_compat is at 208 and sb_features_ro_compat at 212), and
// XFS_SB_FEAT_INCOMPAT_EXCHRANGE and XFS_SB_FEAT_INCOMPAT_PARENT are its bits
// 6 and 7.
constexpr size_t kFeaturesIncompatOffset = 216;
constexpr size_t kSuperblockBytes = kFeaturesIncompatOffset + 4;
constexpr uint32_t kExchangeRange = 1U << 6;
constexpr uint32_t kParentPointers = 1U << 7;
constexpr uint32_t kMagic = 0x58465342;  // "XFSB"
constexpr unsigned kByteBits = 8;

uint32_t BigEndian32(std::span<const unsigned char> bytes) {
  uint32_t value = 0;
  for (size_t i = 0; i < sizeof(value); ++i) {
    value = (value << kByteBits) | bytes[i];
  }
  return value;
}

TEST(XfsFeaturesTest, TheDiskHasExchangeRangeAndParentPointers) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor disk,
      BackingOpenat(DirFd::kCwd, "/dev/vdb", O_RDONLY | O_CLOEXEC, 0));
  std::array<unsigned char, kSuperblockBytes> superblock = {};
  ASSERT_OK_AND_ASSIGN(
      size_t got, BackingPread(disk, superblock.data(), superblock.size(), 0));
  ASSERT_EQ(got, superblock.size());
  ASSERT_EQ(BigEndian32(superblock), kMagic) << "vdb is not an xfs";
  uint32_t incompat =
      BigEndian32(std::span(superblock).subspan(kFeaturesIncompatOffset));
  EXPECT_NE(incompat & kExchangeRange, 0U) << "features_incompat " << incompat;
  EXPECT_NE(incompat & kParentPointers, 0U) << "features_incompat " << incompat;
}

}  // namespace
}  // namespace dcfs
