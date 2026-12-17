// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// //tools:tree_checks names every test that judges the whole tree. MATCHING
// is the genquery :tree_check_candidates (the criterion beside TREE_CHECKS in
// tools/BUILD.bazel), SUITE the labels of TREE_CHECKS, which the suite is made
// from. A new test of that kind fails here until it is listed.
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"
#include "tools/tree_checks.h"

namespace dcfs {
namespace {

using ::testing::IsEmpty;

std::vector<std::string> Lines(const std::string &variable) {
  std::string path = RequiredVariable(variable);
  absl::StatusOr<std::string> contents = ReadFileToString(path);
  EXPECT_TRUE(contents.ok())
      << "cannot read " << path << ": " << contents.status();
  return absl::StrSplit(contents.value_or(""), '\n', absl::SkipEmpty());
}

TEST(TreeChecks, TheSuiteIsEveryWholeTreeTest) {
  std::vector<std::string> matching = Lines("MATCHING");
  std::vector<std::string> problems =
      CheckTreeChecksList(matching, Lines("SUITE"));
  EXPECT_THAT(problems, IsEmpty()) << absl::StrJoin(problems, "\n");
  EXPECT_GT(matching.size(), 10u);
}

}  // namespace
}  // namespace dcfs
