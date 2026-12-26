// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Holds guest/pjdfstest.shards (which shard of guest/pjdfstest.sh runs which
// .t file) to the pjdfstest tests' tree, BUILD.bazel's PJDFSTEST_SHARDS and
// guest/pjdfstest.checks: every .t file and every entry of the lists of
// failures is in exactly one shard, so a new directory fails here. The
// script's own filter_shard runs in the guest's busybox sh and awk over the
// real files (PJDFSTEST_* name them in the environment).
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/spawn.h"
#include "test/qemu/test_environment_value.h"

namespace {

using ::absl_testing::IsOk;
using ::dcfs::TestEnvironmentValue;
using ::testing::IsEmpty;

// The length of "\n}\n", which ends a shell function in the script.
constexpr size_t kFunctionEndLength = 3;

std::string ReadFile(const std::string &path) {
  absl::StatusOr<std::string> text = dcfs::ReadFileToString(path);
  EXPECT_TRUE(text.ok()) << "cannot read " << path << ": " << text.status();
  return text.value_or("");
}

// The non-empty lines of `text` that are not comments.
std::vector<std::string> DataLines(const std::string &text) {
  std::vector<std::string> lines;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    if (!absl::StartsWith(line, "#")) lines.emplace_back(line);
  }
  return lines;
}

class PjdfstestShardsTest : public testing::Test {
 protected:
  void SetUp() override {
    work_ = absl::StrCat(TestEnvironmentValue("TEST_TMPDIR"), "/guest");
    ASSERT_THAT(dcfs::MakeDirectory(work_), IsOk());
    ASSERT_THAT(dcfs::MakeDirectory(work_ + "/root"), IsOk());
    ASSERT_THAT(dcfs::WriteStringToFile(
                    work_ + "/root/pjdfstest.shards",
                    ReadFile(TestEnvironmentValue("PJDFSTEST_TABLE"))),
                IsOk());
  }

  void TearDown() override { dcfs::RemoveAll(work_); }

  // What the guest's busybox sh prints for `commands`; busybox's own awk
  // applet runs the program, as in the guest.
  std::pair<std::string, int> RunSh(const std::string &commands) {
    EXPECT_THAT(dcfs::WriteStringToFile(work_ + "/run.sh", commands), IsOk());
    std::vector<std::string> argv = {TestEnvironmentValue("PJDFSTEST_BUSYBOX"),
                                     "sh", work_ + "/run.sh"};
    absl::StatusOr<dcfs::SpawnResult> result =
        dcfs::Spawn(argv[0], argv, {.capture = dcfs::SpawnCapture::kStdout});
    if (!result.ok()) {
      ADD_FAILURE() << result.status();
      return {"", -1};
    }
    return {result->output, result->wait_status};
  }

  // The lines of `input` that the guest's filter_shard keeps for `shard`.
  std::vector<std::string> Filter(std::string_view shard,
                                  const std::string &input) {
    std::string script = ReadFile(TestEnvironmentValue("PJDFSTEST_SCRIPT"));
    size_t begin = script.find("\nfilter_shard() {");
    size_t end = script.find("\n}\n", begin);
    EXPECT_NE(begin, std::string::npos);
    EXPECT_THAT(dcfs::WriteStringToFile(work_ + "/input.txt", input), IsOk());
    auto [output, status] = RunSh(
        absl::StrCat("PJD_ROOT=", work_, "/root\nPJD_SHARD=", shard,
                     script.substr(begin, end + kFunctionEndLength - begin),
                     "filter_shard < ", work_, "/input.txt\n"));
    EXPECT_EQ(status, 0);
    return absl::StrSplit(output, '\n', absl::SkipEmpty());
  }

  // The shards of BUILD.bazel (PJDFSTEST_SHARDS).
  static std::vector<std::string> BuildShards() {
    return absl::StrSplit(TestEnvironmentValue("PJDFSTEST_SHARDS"), ' ',
                          absl::SkipEmpty());
  }

  // "<dir>/<file>.t" of every .t file of the tests' tree.
  static std::vector<std::string> TestFiles() {
    std::vector<std::string> files;
    for (std::string_view path : absl::StrSplit(
             TestEnvironmentValue("PJDFSTEST_TESTS"), ' ', absl::SkipEmpty())) {
      size_t at = path.find("/tests/");
      if (at == std::string_view::npos || !absl::EndsWith(path, ".t")) continue;
      files.emplace_back(path.substr(at + std::string_view("/tests/").size()));
    }
    absl::c_sort(files);
    return files;
  }

  // The shards that keep each line of `lines`, by line.
  absl::btree_map<std::string, std::vector<std::string>> ShardsOf(
      const std::vector<std::string> &lines) {
    std::string input = absl::StrCat(absl::StrJoin(lines, "\n"), "\n");
    absl::btree_map<std::string, std::vector<std::string>> shards_of;
    for (const std::string &shard : BuildShards()) {
      for (const std::string &line : Filter(shard, input)) {
        shards_of[line].push_back(shard);
      }
    }
    return shards_of;
  }

  std::string work_;
};

// The script parses as the guest's shell reads it.
TEST_F(PjdfstestShardsTest, TheScriptParsesInTheGuestsShell) {
  auto [output, status] = RunSh(absl::StrCat(
      "exec ", TestEnvironmentValue("PJDFSTEST_BUSYBOX"), " sh -n ",
      TestEnvironmentValue("PJDFSTEST_SCRIPT"), " 2>&1\n"));
  EXPECT_EQ(status, 0) << output;
  EXPECT_THAT(output, IsEmpty());
}

TEST_F(PjdfstestShardsTest, TheTreeHasTestFiles) {
  EXPECT_GT(TestFiles().size(), 100u);
}

TEST_F(PjdfstestShardsTest, TheShardsAreBuildsTablesAndChecks) {
  std::vector<std::string> build = BuildShards();
  absl::btree_set<std::string> table;
  for (const std::string &line :
       DataLines(ReadFile(TestEnvironmentValue("PJDFSTEST_TABLE")))) {
    table.insert(line.substr(0, line.find(' ')));
  }
  absl::btree_set<std::string> checks;
  for (const std::string &line :
       DataLines(ReadFile(TestEnvironmentValue("PJDFSTEST_CHECKS")))) {
    checks.insert(line.substr(0, line.find(' ')));
  }
  absl::btree_set<std::string> expected(build.begin(), build.end());
  EXPECT_EQ(table, expected) << "pjdfstest.shards against PJDFSTEST_SHARDS";
  EXPECT_EQ(checks, expected) << "pjdfstest.checks against PJDFSTEST_SHARDS";
}

// A file in no shard is never run and one in two is run twice; a new
// directory of the suite is in the first state until the table names it.
TEST_F(PjdfstestShardsTest, EveryTestFileIsInExactlyOneShard) {
  std::vector<std::string> files = TestFiles();
  auto shards_of = ShardsOf(files);
  for (const std::string &file : files) {
    EXPECT_THAT(shards_of[file], testing::SizeIs(1))
        << file << " is in " << absl::StrJoin(shards_of[file], ", ")
        << " (guest/pjdfstest.shards)";
  }
}

TEST_F(PjdfstestShardsTest, EveryShardHasTestFiles) {
  std::vector<std::string> files = TestFiles();
  auto shards_of = ShardsOf(files);
  absl::btree_set<std::string> used;
  for (const auto &[file, shards] : shards_of) {
    used.insert(shards.begin(), shards.end());
  }
  std::vector<std::string> build = BuildShards();
  EXPECT_EQ(used, absl::btree_set<std::string>(build.begin(), build.end()));
}

// A guest judges only its own entries of the lists: each entry of every list
// of failures ("<dir>/<file>.t:<n>") is in exactly one shard.
TEST_F(PjdfstestShardsTest, EveryListedFailureIsJudgedByExactlyOneShard) {
  absl::btree_set<std::string> distinct;
  for (std::string_view path : absl::StrSplit(
           TestEnvironmentValue("PJDFSTEST_LISTS"), ' ', absl::SkipEmpty())) {
    for (const std::string &line : DataLines(ReadFile(std::string(path)))) {
      distinct.insert(line);
    }
  }
  ASSERT_THAT(distinct, testing::Not(IsEmpty()));
  std::vector<std::string> entries(distinct.begin(), distinct.end());
  auto shards_of = ShardsOf(entries);
  for (const std::string &entry : entries) {
    EXPECT_THAT(shards_of[entry], testing::SizeIs(1)) << entry;
  }
}

}  // namespace
