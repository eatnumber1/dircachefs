// SPDX-License-Identifier: MIT
// Host-side checks of @debian_lane//:flat, read by tar_tree.h (a test tool
// only); docs/plan/notes/rootfs-design-2026-10-28.md says why. The checks'
// own self-check, on tars made by hand, is tar_tree_test.
//   Files  every path of LANE_ROOTFS_PATHS exists, resolved through the
//          tar's symlinks; `a|b` lists alternatives
//   Links  every symlink and hard link stays inside the tar (absolute
//          targets read from its root)
#include <cstdlib>
#include <string>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_split.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "third_party/debian/tar_tree.h"

namespace dcfs::tar_tree {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::IsEmpty;
using ::testing::Not;

// The members of the tar the test is given; the test fails if it is not one.
std::vector<TarEntry> Flat() {
  const char *path = std::getenv("LANE_ROOTFS_TAR");
  if (path == nullptr) {
    ADD_FAILURE() << "LANE_ROOTFS_TAR is not set";
    return {};
  }
  absl::StatusOr<std::string> data = testonly::ReadFileToString(path);
  EXPECT_THAT(data, IsOk());
  absl::StatusOr<std::vector<TarEntry>> entries = ReadTar(data.value_or(""));
  EXPECT_THAT(entries, IsOk());
  // An empty listing would pass every check.
  EXPECT_THAT(entries, IsOkAndHolds(Not(IsEmpty())));
  return entries.value_or(std::vector<TarEntry>());
}

TEST(LaneRootfs, Files) {
  const char *paths = std::getenv("LANE_ROOTFS_PATHS");
  ASSERT_NE(paths, nullptr);
  const std::vector<std::string> wanted =
      absl::StrSplit(paths, ' ', absl::SkipEmpty());
  EXPECT_THAT(MissingPaths(Flat(), wanted), IsEmpty());
}

TEST(LaneRootfs, Links) { EXPECT_THAT(LinkProblems(Flat()), IsEmpty()); }

}  // namespace
}  // namespace dcfs::tar_tree
