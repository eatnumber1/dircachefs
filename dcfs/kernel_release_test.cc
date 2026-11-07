// SPDX-License-Identifier: MIT
#include "dcfs/kernel_release.h"

#include <string_view>

#include "gtest/gtest.h"

namespace dcfs {
namespace {

// The release is uname(2)'s: Alpine's 6.12 predates the change, and every
// release from 6.13.0-rc1 on has it.
TEST(SyncfsReportsStoppedExt4Test, FromLinux6Point13On) {
  EXPECT_FALSE(SyncfsReportsStoppedExt4("6.12.114-0-virt"));
  EXPECT_FALSE(SyncfsReportsStoppedExt4("6.12.0"));
  EXPECT_FALSE(SyncfsReportsStoppedExt4("6.1.0"));
  EXPECT_FALSE(SyncfsReportsStoppedExt4("5.15.0-91-generic"));
  EXPECT_TRUE(SyncfsReportsStoppedExt4("6.13.0-rc1"));
  EXPECT_TRUE(SyncfsReportsStoppedExt4("6.13.0"));
  EXPECT_TRUE(SyncfsReportsStoppedExt4("6.18.58-0-virt"));
  EXPECT_TRUE(SyncfsReportsStoppedExt4("6.100.0"));
  EXPECT_TRUE(SyncfsReportsStoppedExt4("7.0.0"));
  EXPECT_TRUE(SyncfsReportsStoppedExt4("7.3.0-rc7"));
}

// What does not start with a major and a minor number is not known to have
// the change, so a sync point keeps its fsync.
TEST(SyncfsReportsStoppedExt4Test, NotAReleaseIsNotKnownToHaveIt) {
  for (std::string_view release :
       {"", "7", "7.", ".13", "x.13", "6.x", "7-rc1", "seven.0", "7-0", "6-13",
        "+7.0", " 7.0", "7.+0", "7. 0", "-7.0"}) {
    EXPECT_FALSE(SyncfsReportsStoppedExt4(release)) << release;
  }
}

}  // namespace
}  // namespace dcfs
