// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/mount_options.h"

#include <string>
#include <vector>

#include "gtest/gtest.h"

namespace dcfs {
namespace {

// What DirCacheFS::Init checks of the mount options main.cc gave libfuse (one
// option to an element): the exact name, not a part of one.
TEST(HasDefaultPermissionsTest, TheNameOfAnElementIsExact) {
  EXPECT_TRUE(
      HasDefaultPermissions(std::vector<std::string>{"default_permissions"}));
  EXPECT_TRUE(HasDefaultPermissions(
      std::vector<std::string>{"allow_other", "default_permissions"}));
  EXPECT_FALSE(HasDefaultPermissions(std::vector<std::string>{}));
  EXPECT_FALSE(HasDefaultPermissions(std::vector<std::string>{
      "allow_other", "default_permissions_not", "xdefault_permissions",
      "default_permission", "default_permissions=1"}));
}

// No caller gives one element two options, so a comma is no separator: the
// name inside a longer element does not count.
TEST(HasDefaultPermissionsTest, ACommaIsNotASeparator) {
  EXPECT_FALSE(HasDefaultPermissions(
      std::vector<std::string>{"allow_other,default_permissions"}));
}

}  // namespace
}  // namespace dcfs
