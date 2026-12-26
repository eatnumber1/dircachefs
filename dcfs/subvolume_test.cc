// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/subvolume.h"

#include <cerrno>
#include <cstdint>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;

// Known vectors: the generation must not change between builds, or a handle
// an NFS client holds across an upgrade would go stale.
TEST(SubvolumeGenerationTest, IsTheXorOfTheUuidsLittleEndianWords) {
  EXPECT_EQ(SubvolumeGeneration({0x12, 0x34, 0x56, 0x78, 0, 0, 0, 0, 0, 0, 0, 0,
                                 0, 0, 0, 0x80}),
            0xf8563412U);
  EXPECT_EQ(SubvolumeGeneration(
                {0x01, 0, 0, 0, 0, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}),
            0x00008001U);
  EXPECT_EQ(
      SubvolumeGeneration({0x9a, 0xbc, 0xde, 0xf0, 0x11, 0x22, 0x33, 0x44, 0x55,
                           0x66, 0x77, 0x88, 0x01, 0x02, 0x03, 0x04}),
      0x3899fadfU);
}

// A fold of 0, from an all-zero uuid or any other, is never the generation:
// FUSE gives 0 to the root.
TEST(SubvolumeGenerationTest, AFoldOfZeroIsTheFixedNonzeroValue) {
  EXPECT_EQ(SubvolumeGeneration({}), kZeroUuidGeneration);
  EXPECT_EQ(SubvolumeGeneration(
                {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}),
            kZeroUuidGeneration);
  SubvolumeUuid ones = {};
  ones.fill(UINT8_MAX);
  EXPECT_EQ(SubvolumeGeneration(ones), kZeroUuidGeneration);
  EXPECT_NE(kZeroUuidGeneration, 0U);
}

TEST(DeriveSubvolumeIdentityTest, TheNodeidIsTwoToThe63PlusTheTreeId) {
  constexpr SubvolumeUuid kUuid = {0x12, 0x34, 0x56, 0x78};
  constexpr uint64_t kTree = 256;
  EXPECT_THAT(DeriveSubvolumeIdentity({.tree_id = kTree, .uuid = kUuid}),
              IsOkAndHolds(SubvolumeIdentity{.nodeid = 0x8000000000000100U,
                                             .generation = 0x78563412U}));
  constexpr uint64_t kLastTree =
      kPlaceholderNodeidBase - kSubvolumeNodeidBase - 1;
  EXPECT_THAT(
      DeriveSubvolumeIdentity({.tree_id = kLastTree}),
      IsOkAndHolds(SubvolumeIdentity{.nodeid = kPlaceholderNodeidBase - 1,
                                     .generation = kZeroUuidGeneration}));
}

// formal/ident.tla's Servable: a tree id at or above 2^62 would reach the
// placeholders' nodeids, or past 2^63 wrap past 2^64 onto a row's
// (known_bugs/ident_files_subvols_wrap).
TEST(DeriveSubvolumeIdentityTest, ATreeIdAtOrAbove2To62IsRefused) {
  absl::StatusOr<SubvolumeIdentity> identity = DeriveSubvolumeIdentity(
      {.tree_id = kPlaceholderNodeidBase - kSubvolumeNodeidBase});
  EXPECT_EQ(StatusToErrno(identity.status()), ENOTSUP);
  EXPECT_EQ(
      StatusToErrno(DeriveSubvolumeIdentity({.tree_id = UINT64_MAX}).status()),
      ENOTSUP);
}

}  // namespace
}  // namespace dcfs
