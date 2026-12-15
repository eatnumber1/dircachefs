// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every program a Debian tree is used for finds its libraries inside the
// tree (closure_check.h). The environment says which:
//   TREE         the tree's directory
//   PROGRAMS     space-separated tree paths of the programs to check, or
//   ALL_ELF      "1": every ELF program in usr/bin and usr/sbin
//   EXTRA_DIRS   space-separated tree directories added to the library path
//   OBJECTS      space-separated specs (closure_check.h, SharedObjects) of
//                the objects programs dlopen
#include <string>
#include <vector>

#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "third_party/debian/closure_check.h"
#include "tools/script_test.h"

namespace dcfs::debian {
namespace {

std::vector<std::string> Words(const std::string &name) {
  return absl::StrSplit(script_test::Env(name), ' ', absl::SkipEmpty());
}

TEST(ClosureTreeTest, NoProgramResolvesOutsideTheTree) {
  std::string tree = script_test::PathFromEnv("TREE");
  ASSERT_FALSE(tree.empty());
  std::vector<std::string> programs = Words("PROGRAMS");
  if (script_test::Env("ALL_ELF") == "1") {
    ASSERT_OK_AND_ASSIGN(programs, ElfPrograms(tree));
  }
  ASSERT_FALSE(programs.empty());
  for (const std::string &spec : Words("OBJECTS")) {
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> objects,
                         SharedObjects(tree, spec));
    ASSERT_FALSE(objects.empty()) << spec;
    programs.insert(programs.end(), objects.begin(), objects.end());
  }
  std::vector<std::string> extra_dirs = Words("EXTRA_DIRS");
  std::vector<std::string> all_problems;
  for (const std::string &program : programs) {
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> problems,
                         Problems(tree, program, extra_dirs));
    all_problems.insert(all_problems.end(), problems.begin(), problems.end());
  }
  EXPECT_THAT(all_problems, testing::IsEmpty())
      << absl::StrJoin(all_problems, "\n");
}

}  // namespace
}  // namespace dcfs::debian
