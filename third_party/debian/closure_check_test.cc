// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// closure_check finds a library that is missing from a Debian tree.
//
// A small tree is cut out of the real one (TREE): the loader, mke2fs and the
// libraries it needs. The check passes on it, and fails once one library, or
// the loader, is deleted.
#include "third_party/debian/closure_check.h"

#include <filesystem>
#include <string>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/strings/match.h"
#include "absl/strings/str_join.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs::debian {
namespace {

namespace fs = std::filesystem;

using ::testing::IsEmpty;
using ::testing::Not;

constexpr char kLoader[] = "usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2";
constexpr char kProgram[] = "usr/sbin/mke2fs";

class ClosureCheckTest : public testing::Test {
 protected:
  void SetUp() override {
    std::string real = script_test::PathFromEnv("TREE");
    ASSERT_OK_AND_ASSIGN(std::string dir, script_test::NewDirectory("cut"));
    tree_ = dir;
    ASSERT_OK_AND_ASSIGN(needed_, Libraries(real, kProgram));
    ASSERT_THAT(needed_, Not(IsEmpty()));
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> problems,
                         Problems(real, kProgram));
    ASSERT_THAT(problems, IsEmpty()) << absl::StrJoin(problems, "\n");
    std::vector<std::string> files = needed_;
    files.emplace_back(kProgram);
    files.emplace_back(kLoader);
    for (const std::string &file : files) {
      fs::create_directories((tree_ / file).parent_path());
      // Copied, not linked: the files of the real tree are links in runfiles.
      fs::copy_file(fs::path(real) / file, tree_ / file,
                    fs::copy_options::overwrite_existing);
    }
  }

  fs::path tree_;
  std::vector<std::string> needed_;
};

TEST_F(ClosureCheckTest, ACompleteTreePasses) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> problems,
                       Problems(tree_.string(), kProgram));
  EXPECT_THAT(problems, IsEmpty()) << absl::StrJoin(problems, "\n");
}

TEST_F(ClosureCheckTest, ADeletedLibraryIsReported) {
  auto victim = absl::c_find_if(needed_, [](const std::string &name) {
    return absl::StrContains(name, "libext2fs");
  });
  ASSERT_NE(victim, needed_.end());
  fs::remove(tree_ / *victim);
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> problems,
                       Problems(tree_.string(), kProgram));
  EXPECT_THAT(absl::StrJoin(problems, "\n"), testing::HasSubstr("libext2fs"));
}

TEST_F(ClosureCheckTest, ADeletedLoaderIsReported) {
  fs::remove(tree_ / kLoader);
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> problems,
                       Problems(tree_.string(), kProgram));
  EXPECT_THAT(problems, Not(IsEmpty()));
}

}  // namespace
}  // namespace dcfs::debian
