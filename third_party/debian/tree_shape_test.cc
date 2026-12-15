// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The Debian trees have the shape host and guest builders rely on (TREES, the
// directories, space-separated): no merged-usr links, which a consumer of a
// tree artifact gets expanded into copies (F1338 S0, M7), no documentation, and
// the loader where the wrappers call it. (Bazel itself refuses a tree with an
// absolute or dangling symlink: tree_links_test has the cases.)
#include <filesystem>
#include <string>
#include <vector>

#include "absl/strings/str_split.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs::debian {
namespace {

namespace fs = std::filesystem;

TEST(TreeShapeTest, TheTreesAreShapedForTheirUsers) {
  std::vector<std::string> trees =
      absl::StrSplit(script_test::Env("TREES"), ' ', absl::SkipEmpty());
  ASSERT_FALSE(trees.empty());
  for (const std::string &name : trees) {
    fs::path tree = fs::absolute(name);
    SCOPED_TRACE(tree.string());
    for (const char *merged : {"bin", "sbin", "lib", "lib64"}) {
      EXPECT_FALSE(fs::exists(fs::symlink_status(tree / merged))) << merged;
    }
    EXPECT_FALSE(fs::exists(tree / "usr/share/doc"));
    EXPECT_FALSE(fs::exists(tree / "usr/share/man"));
    EXPECT_TRUE(fs::is_regular_file(
        tree / "usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2"));
  }
}

}  // namespace
}  // namespace dcfs::debian
