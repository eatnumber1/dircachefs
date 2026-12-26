// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "fusewire/fuse_mount.h"

#include <string>
#include <vector>

#include "gtest/gtest.h"

namespace dcfs {
namespace {

// dcfs's options first, then the device, the root's type (a directory, in
// octal) and the ids: libfuse's order (lib/mount.c, fuse_mount_sys).
TEST(FuseMountDataTest, ItIsTheOptionsThenTheDeviceRootAndIds) {
  std::vector<std::string> options = {"default_permissions", "allow_other"};
  EXPECT_EQ(FuseMountData(options, "fd=7", 0, 0),
            "default_permissions,allow_other,fd=7,rootmode=40000,user_id=0,"
            "group_id=0");
  EXPECT_EQ(FuseMountData({}, "fd=12", 1000, 2000),
            "fd=12,rootmode=40000,user_id=1000,group_id=2000");
}

// An option goes in as it is: a quoted context with commas and a backslash
// reaches the kernel as written, which keeps the quoted value whole.
TEST(FuseMountDataTest, AnOptionIsNotEscaped) {
  std::vector<std::string> options = {
      "default_permissions", "allow_other",
      R"(context="system_u:object_r:t\x:s0:c1,c2")"};
  EXPECT_EQ(FuseMountData(options, "fd=3", 0, 0),
            R"(default_permissions,allow_other,)"
            R"(context="system_u:object_r:t\x:s0:c1,c2",)"
            "fd=3,rootmode=40000,user_id=0,group_id=0");
}

}  // namespace
}  // namespace dcfs
