// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The lifetime table's dependencies (//dcfs:lifetime_table_deps, a genquery
// of every rule of this repository it depends on, $LIFETIME_TABLE_DEPS)
// against dcfs/lifetime_table_deps.txt ($LIFETIME_TABLE_GOLDEN):
// dcfs/lifetime_table.h promises no system call, no database and no clock,
// and a new dependency is how one would arrive.
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_split.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

// The labels of `text`, one a line; a line starting with `#` is a comment.
std::vector<std::string> Labels(std::string_view text) {
  std::vector<std::string> labels;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    if (!absl::StartsWith(line, "#")) labels.emplace_back(line);
  }
  return labels;
}

TEST(LifetimeTableDepsTest, AreTheGoldensOnly) {
  ASSERT_OK_AND_ASSIGN(
      std::string graph,
      ReadFileToString(RequiredVariable("LIFETIME_TABLE_DEPS")));
  ASSERT_OK_AND_ASSIGN(
      std::string golden,
      ReadFileToString(RequiredVariable("LIFETIME_TABLE_GOLDEN")));
  EXPECT_EQ(Labels(graph), Labels(golden))
      << "the lifetime table's dependencies changed: it must make no system "
         "call, open no database and read no clock (dcfs/lifetime_table.h); "
         "a new dependency that keeps that is a deliberate edit of "
         "dcfs/lifetime_table_deps.txt";
}

}  // namespace
}  // namespace dcfs
