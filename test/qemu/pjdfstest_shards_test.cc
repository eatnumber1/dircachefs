// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Holds guest/pjdfstest.shards (which shard runs which .t file) to the
// pjdfstest tests' tree, BUILD.bazel's PJDFSTEST_SHARDS and
// guest/pjdfstest.checks: every .t file and every entry of the lists of
// failures is in exactly one shard, so a new directory fails here. The files
// of a shard are those that the guests' own code finds (guest/pjdfstest.h).
#include <cstddef>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/match.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/pjdfstest.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {
namespace {

using ::testing::IsEmpty;
using ::testing::SizeIs;

// The first word of each line of `text` that is not a comment.
absl::btree_set<std::string> FirstWords(std::string_view text) {
  absl::btree_set<std::string> words;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    if (!line.starts_with('#')) words.emplace(line.substr(0, line.find(' ')));
  }
  return words;
}

class PjdfstestShardsTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        table_, ReadFileToString(TestEnvironmentValue("PJDFSTEST_TABLE")));
    constexpr std::string_view kTests = "/tests/";
    std::string tests;
    for (std::string_view path : absl::StrSplit(
             TestEnvironmentValue("PJDFSTEST_TESTS"), ' ', absl::SkipEmpty())) {
      size_t at = path.find(kTests);
      if (at == std::string_view::npos || !absl::EndsWith(path, ".t")) continue;
      tests = path.substr(0, at + kTests.size() - 1);
      files_.emplace_back(path.substr(at + kTests.size()));
    }
    for (const std::string &shard : build_) {
      ASSERT_OK_AND_ASSIGN(files_of_[shard],
                           PjdfstestShard(tests, table_, shard));
    }
  }

  // The shards of BUILD.bazel (PJDFSTEST_SHARDS).
  absl::btree_set<std::string> build_ = absl::StrSplit(
      TestEnvironmentValue("PJDFSTEST_SHARDS"), ' ', absl::SkipEmpty());
  std::string table_;
  // "<dir>/<file>.t" of every .t file of the tests' tree.
  std::vector<std::string> files_;
  // By shard.
  absl::btree_map<std::string, std::vector<std::string>> files_of_;
};

TEST_F(PjdfstestShardsTest, TheTreeHasTestFiles) {
  EXPECT_THAT(files_, SizeIs(testing::Gt(100)));
}

TEST_F(PjdfstestShardsTest, TheShardsAreBuildsTablesAndChecks) {
  EXPECT_EQ(FirstWords(table_), build_)
      << "pjdfstest.shards against PJDFSTEST_SHARDS";
  ASSERT_OK_AND_ASSIGN(
      std::string checks,
      ReadFileToString(TestEnvironmentValue("PJDFSTEST_CHECKS")));
  EXPECT_EQ(FirstWords(checks), build_)
      << "pjdfstest.checks against PJDFSTEST_SHARDS";
}

// A file in no shard is never run and one in two is run twice; a new
// directory of the suite is in the first state until the table names it.
TEST_F(PjdfstestShardsTest, EveryTestFileIsInExactlyOneShard) {
  std::vector<std::string> in_shards;
  for (const auto &[shard, files] : files_of_) {
    in_shards.insert(in_shards.end(), files.begin(), files.end());
  }
  EXPECT_THAT(in_shards, testing::UnorderedElementsAreArray(files_))
      << "guest/pjdfstest.shards";
}

// A guest judges only its own entries of the lists: each entry of every list
// of failures ("<dir>/<file>.t:<n>") is in exactly one shard.
TEST_F(PjdfstestShardsTest, EveryListedFailureIsJudgedByExactlyOneShard) {
  for (std::string_view path : absl::StrSplit(
           TestEnvironmentValue("PJDFSTEST_LISTS"), ' ', absl::SkipEmpty())) {
    ASSERT_OK_AND_ASSIGN(std::string list, ReadFileToString(std::string(path)));
    std::vector<std::string> judged;
    for (const auto &[shard, files] : files_of_) {
      absl::c_copy(PjdfstestListed(list, files), std::back_inserter(judged));
    }
    absl::btree_set<std::string> entries = FirstWords(list);
    EXPECT_THAT(entries, testing::Not(IsEmpty())) << path;
    EXPECT_THAT(judged, testing::UnorderedElementsAreArray(entries)) << path;
  }
}

}  // namespace
}  // namespace dcfs
