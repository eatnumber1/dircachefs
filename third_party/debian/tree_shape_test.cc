// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The Debian trees have the shape host and guest builders rely on (TREES, the
// directories, space-separated; TEST_TREE is the one tests carry): no
// merged-usr links, which a consumer of a tree artifact gets expanded into
// copies (F1338 S0, M7), no documentation, and the loader where the wrappers
// call it. (Bazel itself refuses a tree with an absolute or dangling symlink:
// tree_links_test has the cases.)
#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

namespace fs = std::filesystem;

TEST(TreeShapeTest, TheTreesAreShapedForTheirUsers) {
  std::vector<std::string> trees =
      absl::StrSplit(ScriptEnv("TREES"), ' ', absl::SkipEmpty());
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

// Every guest test carries TEST_TREE in its runfiles, and an executor links and
// unlinks each file of it per test: with the kernel builds' tools in it (9,490
// files as staged) that took over a minute when an executor's disk was slow,
// and tests of a few seconds timed out.
TEST(TreeShapeTest, TheTreeOfTheTestsIsSmall) {
  // chosen: the tree has about 850 files and directories; a tool with its
  // libraries fits, a language's modules do not.
  constexpr size_t kMostEntries = 1000;
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> entries,
                       ListTree(ScriptPathFromEnv("TEST_TREE")));
  EXPECT_FALSE(entries.empty());
  EXPECT_LE(entries.size(), kMostEntries);
}

}  // namespace
}  // namespace dcfs
