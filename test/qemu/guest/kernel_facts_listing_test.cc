// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Kernel facts: a name that nobody changes comes exactly once from one open
// directory, though others are made, removed and renamed between two calls of
// getdents64 and the directory grows or shrinks through the forms that its file
// system has for it. A reading of a directory that dcfs keeps while a request
// is interrupted rests on it (row F3120).
#include <string>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/listing_under_change.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// Not applied: an xfs directory whose map of extents is a b-tree. The place is
// an offset in the directory's data, and the map only finds the block of it
// (fs/xfs/xfs_dir2_readdir.c:xfs_dir2_leaf_getdents, Linux v6.18).
TEST(ListingFactsTest, AnUnchangedNameComesOnce) {
  ExpectKeptNamesOnceInEachShape(TestTmp(), TestTmp(), TestTmp());
}

TEST(ListingFactsTest, AnUnchangedNameComesOnceFromTmpfs) {
  std::string tmpfs = absl::StrCat(TestTmp(), "/tmpfs");
  ASSERT_THAT(Mkdir(tmpfs), IsOk());
  ASSERT_THAT(BackingMount("tmpfs", tmpfs, "tmpfs", 0, nullptr), IsOk());
  ExpectKeptNamesOnceInEachShape(tmpfs, tmpfs, tmpfs);
  EXPECT_THAT(BackingUmount2(tmpfs, 0), IsOk());
}

}  // namespace
}  // namespace dcfs
