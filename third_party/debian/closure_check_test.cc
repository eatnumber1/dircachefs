// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// closure_check finds a library that is missing from a Debian tree.
//
// A small tree is cut out of the real one (TREE): the loader, mke2fs and the
// libraries it needs. The check passes on it, and fails once one library, or
// the loader, is deleted.
#include "third_party/debian/closure_check.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

namespace fs = std::filesystem;

using ::testing::IsEmpty;
using ::testing::Not;

constexpr char kLoader[] = "usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2";
constexpr char kProgram[] = "usr/sbin/mke2fs";

class ClosureCheckTest : public testing::Test {
 protected:
  void SetUp() override {
    std::string real = ScriptPathFromEnv("TREE");
    ASSERT_OK_AND_ASSIGN(std::string dir, ScriptNewDirectory("cut"));
    tree_ = dir;
    cut_ = dir;
    ASSERT_OK_AND_ASSIGN(needed_, Libraries(real, kProgram));
    ASSERT_THAT(needed_, Not(IsEmpty()));
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> problems,
                         Problems(real, kProgram));
    ASSERT_THAT(problems, IsEmpty()) << absl::StrJoin(problems, "\n");
    std::vector<std::string> files = needed_;
    files.emplace_back(kProgram);
    // The loader may be among the needed libraries already; a second copy
    // over the first (read-only, as the tree's files are) is refused.
    if (absl::c_find(files, kLoader) == files.end()) {
      files.emplace_back(kLoader);
    }
    for (const std::string &file : files) {
      fs::create_directories((tree_ / file).parent_path());
      // Copied, not linked: the files of the real tree are links in runfiles.
      fs::copy_file(fs::path(real) / file, tree_ / file,
                    fs::copy_options::overwrite_existing);
    }
  }

  fs::path tree_;
  std::string cut_;  // tree_, as text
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

// A sandbox stages each file of the tree as an absolute link to the same
// path in the real tree; those are the tree's programs. A link the tree
// itself holds (an alias, here relative) is not a program of its own.
TEST_F(ClosureCheckTest, AStagedLinkIsAProgramAndAnAliasIsNot) {
  ASSERT_OK_AND_ASSIGN(std::string staged, ScriptNewDirectory("staged"));
  ASSERT_THAT(syscalls::mkdir(absl::StrCat(staged, "/usr"), 0755),
              absl_testing::IsOk());
  ASSERT_THAT(syscalls::mkdir(absl::StrCat(staged, "/usr/sbin"), 0755),
              absl_testing::IsOk());
  ASSERT_THAT(syscalls::symlink(absl::StrCat(cut_, "/", kProgram),
                                absl::StrCat(staged, "/", kProgram)),
              absl_testing::IsOk());
  ASSERT_THAT(
      syscalls::symlink("mke2fs", absl::StrCat(staged, "/usr/sbin/mkfs.ext4")),
      absl_testing::IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> programs, ElfPrograms(staged));
  EXPECT_THAT(programs, testing::ElementsAre(kProgram));
}

// The same for a library: a staged link is listed, an alias beside it is not.
TEST_F(ClosureCheckTest, AStagedLinkIsALibraryAndAnAliasIsNot) {
  auto lib = absl::c_find_if(needed_, [](const std::string &name) {
    return absl::StrContains(name, "libext2fs");
  });
  ASSERT_NE(lib, needed_.end());
  std::string directory = lib->substr(0, lib->rfind('/'));
  std::string name = lib->substr(lib->rfind('/') + 1);
  ASSERT_OK_AND_ASSIGN(std::string staged, ScriptNewDirectory("staged_lib"));
  std::string at = staged;
  for (std::string_view part : absl::StrSplit(directory, '/')) {
    absl::StrAppend(&at, "/", part);
    ASSERT_THAT(syscalls::mkdir(at, 0755), absl_testing::IsOk());
  }
  ASSERT_THAT(syscalls::symlink(absl::StrCat(cut_, "/", *lib),
                                absl::StrCat(staged, "/", *lib)),
              absl_testing::IsOk());
  ASSERT_THAT(syscalls::symlink(name, absl::StrCat(staged, "/", directory,
                                                   "/libext2fs-alias.so")),
              absl_testing::IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> found,
      SharedObjects(staged, absl::StrCat(directory, "@libext2fs")));
  EXPECT_THAT(found, testing::ElementsAre(*lib));
}

TEST_F(ClosureCheckTest, ADeletedLoaderIsReported) {
  fs::remove(tree_ / kLoader);
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> problems,
                       Problems(tree_.string(), kProgram));
  EXPECT_THAT(problems, Not(IsEmpty()));
}

}  // namespace
}  // namespace dcfs
