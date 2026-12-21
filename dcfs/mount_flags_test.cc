// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/mount_flags.h"

#include <sys/statvfs.h>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;

// A mount whose f_flag has the three flags `flags` names, and some other
// flags of statvfs that are no business of the mirror.
struct statvfs StatvfsOf(const MountFlags &flags, bool others) {
  struct statvfs vfs = {};
  if (flags.nosuid) vfs.f_flag |= ST_NOSUID;
  if (flags.nodev) vfs.f_flag |= ST_NODEV;
  if (flags.noexec) vfs.f_flag |= ST_NOEXEC;
  if (others) vfs.f_flag |= ST_RDONLY | ST_NOATIME | ST_RELATIME;
  return vfs;
}

// Whether `actual` has the three flags `expected` names.
void ExpectFlags(const MountFlags &actual, const MountFlags &expected) {
  EXPECT_EQ(actual.nosuid, expected.nosuid);
  EXPECT_EQ(actual.nodev, expected.nodev);
  EXPECT_EQ(actual.noexec, expected.noexec);
}

// The dcfs mount has the backing mount's three flags, set or not, for all
// eight combinations, and no other flag of f_flag changes them.
TEST(MountFlagsTest, TheFlagsAreTheBackingMounts) {
  for (bool nosuid : {false, true}) {
    for (bool nodev : {false, true}) {
      for (bool noexec : {false, true}) {
        MountFlags flags = {.nosuid = nosuid, .nodev = nodev, .noexec = noexec};
        ExpectFlags(MountFlagsOf(StatvfsOf(flags, false)), flags);
        ExpectFlags(MountFlagsOf(StatvfsOf(flags, true)), flags);
      }
    }
  }
}

// libfuse's mount starts at nosuid,nodev: each flag is named so that it ends
// as the backing's.
TEST(MountFlagsTest, EveryFlagIsNamedToLibfuse) {
  for (bool nosuid : {false, true}) {
    for (bool nodev : {false, true}) {
      for (bool noexec : {false, true}) {
        EXPECT_THAT(
            LibfuseMountFlags(
                {.nosuid = nosuid, .nodev = nodev, .noexec = noexec}),
            ElementsAre(nosuid ? "nosuid" : "suid", nodev ? "nodev" : "dev",
                        noexec ? "noexec" : "exec"))
            << nosuid << nodev << noexec;
      }
    }
  }
}

}  // namespace
}  // namespace dcfs
