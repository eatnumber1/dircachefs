// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/mount_options.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::Optional;

// Step 15.8: both are always there, in this order, whatever else is named.
TEST(MountOptionsTest, DefaultPermissionsAndAllowOtherComeFirst) {
  EXPECT_THAT(
      BuildMountOptions({}),
      IsOkAndHolds(Field(&MountOptions::options,
                         ElementsAre("default_permissions", "allow_other"))));
}

TEST(MountOptionsTest, FuseOptFollows) {
  std::vector<std::string> fuse_opt = {"suid", "dev"};
  EXPECT_THAT(BuildMountOptions(fuse_opt),
              IsOkAndHolds(Field(&MountOptions::options,
                                 ElementsAre("default_permissions",
                                             "allow_other", "suid", "dev"))));
}

TEST(MountOptionsTest, MaxReadIsKept) {
  std::vector<std::string> fuse_opt = {"max_read=65536"};
  EXPECT_THAT(BuildMountOptions(fuse_opt),
              IsOkAndHolds(Field(&MountOptions::max_read, Optional(65536u))));
  std::vector<std::string> bad = {"max_read=lots"};
  EXPECT_THAT(BuildMountOptions(bad),
              IsOkAndHolds(Field(&MountOptions::max_read, std::nullopt)));
}

// dcfs adds default_permissions itself: naming it is a mistake about what
// dcfs does, reported rather than passed through twice.
TEST(MountOptionsTest, FuseOptNamingDefaultPermissionsIsRedundant) {
  std::vector<std::string> fuse_opt = {"suid", "default_permissions"};
  EXPECT_THAT(BuildMountOptions(fuse_opt),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("default_permissions")));
}

TEST(MountOptionsTest, FuseOptNamingAllowOtherIsRedundant) {
  for (const char *named : {"allow_other", "suid,allow_other"}) {
    std::vector<std::string> fuse_opt = {named};
    EXPECT_THAT(BuildMountOptions(fuse_opt),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("allow_other is redundant")));
  }
}

// auto_unmount would have fusermount3 unmount dcfs when the daemon dies,
// showing the directory beneath: when dcfs is mounted over its own source,
// writes would then reach the backing behind dcfs's back. A dead dcfs mount
// stays in place and fails with ENOTCONN instead (README.md).
TEST(MountOptionsTest, FuseOptNamingAutoUnmountIsRefused) {
  // libfuse undoes a backslash escape before it matches an option
  // (fuse_opt.c, process_real_option_group), so an escaped name is the same
  // option.
  for (std::string_view named :
       {"auto_unmount", "suid,auto_unmount", "auto\\_unmount",
        "\\141uto_unmount", "suid\\,x,auto_unmount",
        // libfuse hands an option on as a C string, so \000 ends it.
        "auto_unmount\\000x"}) {
    std::vector<std::string> fuse_opt = {std::string(named)};
    EXPECT_THAT(BuildMountOptions(fuse_opt),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("auto_unmount is refused")));
  }
}

TEST(MountOptionsTest, FuseOptNamingAnEscapedDcfsOptionIsRedundant) {
  for (std::string_view named : {"default\\_permissions", "\\141llow_other"}) {
    std::vector<std::string> fuse_opt = {std::string(named)};
    EXPECT_THAT(BuildMountOptions(fuse_opt),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("is redundant")));
  }
}

// An escaped comma is part of the option's value, as libfuse reads it.
TEST(MountOptionsTest, FuseOptEscapedCommaDoesNotSplit) {
  std::vector<std::string> fuse_opt = {"fsname=a\\,auto_unmount"};
  EXPECT_THAT(BuildMountOptions(fuse_opt), IsOk());
}

TEST(MountOptionsTest, HasDefaultPermissions) {
  EXPECT_TRUE(
      HasDefaultPermissions(std::vector<std::string>{"default_permissions"}));
  EXPECT_TRUE(HasDefaultPermissions(
      std::vector<std::string>{"allow_other,default_permissions"}));
  EXPECT_FALSE(HasDefaultPermissions(std::vector<std::string>{}));
  EXPECT_FALSE(HasDefaultPermissions(std::vector<std::string>{
      "allow_other", "default_permissions_not", "xdefault_permissions"}));
}

}  // namespace
}  // namespace dcfs
