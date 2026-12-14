// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of .github/ci/shard.sh: over a canned target list,
// every target is in exactly one shard, the partition is stable (the same for
// any input order and with duplicates), and each size is spread over the
// shards. The script is SHARD_SH.
#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs::script_test {
namespace {

using ::testing::ElementsAreArray;
using ::testing::Not;

constexpr size_t kShards = 4;

std::vector<std::string> Input() {
  return {"large //t:large_d",       "small //a:small_1",
          "medium //m:medium_1",     "small //a:small_2",
          "enormous //e:enormous_a", "small //a:small_3",
          "large //t:large_a",       "small //a:small_4",
          "medium //m:medium_2",     "enormous //e:enormous_b",
          "large //t:large_b",       "small //a:small_5",
          "medium //m:medium_3",     "large //t:large_c",
          "enormous //e:enormous_c"};
}

class ShardTest : public ::testing::Test {
 protected:
  void SetUp() override {
    script_ = PathFromEnv("SHARD_SH");
    ASSERT_OK_AND_ASSIGN(dir_, NewDirectory("shard"));
  }

  // The script over `lines` with `args`.
  absl::StatusOr<Outcome> Run(const std::vector<std::string> &lines,
                              const std::vector<std::string> &args) {
    std::string input = absl::StrCat(absl::StrJoin(lines, "\n"), "\n");
    std::string path = absl::StrCat(dir_, "/input");
    RETURN_IF_ERROR(WriteFile(path, input));
    return RunScript(script_, args, {.stdin_file = path});
  }

  // The lines of shard `i` of `n` over `lines`; the script must succeed.
  absl::StatusOr<std::vector<std::string>> Shard(
      const std::vector<std::string> &lines, size_t i, size_t n) {
    ASSIGN_OR_RETURN(Outcome run,
                     Run(lines, {absl::StrCat(i), absl::StrCat(n)}));
    if (run.exit_code != 0) {
      return absl::InternalError(
          absl::StrCat("exit ", run.exit_code, ": ", run.output));
    }
    return std::vector<std::string>(
        absl::StrSplit(run.output, '\n', absl::SkipEmpty()));
  }

  std::string script_;
  std::string dir_;
};

// Each shard is not empty and has one of the four large tests: the sizes are
// dealt out in turn.
TEST_F(ShardTest, EveryShardHasOneOfTheLargeTests) {
  for (size_t i = 0; i < kShards; ++i) {
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> shard,
                         Shard(Input(), i, kShards));
    EXPECT_FALSE(shard.empty()) << "shard " << i << " is empty";
    EXPECT_EQ(absl::c_count_if(shard,
                               [](const std::string &line) {
                                 return line.find(":large_") !=
                                        std::string::npos;
                               }),
              1)
        << "shard " << i;
  }
}

TEST_F(ShardTest, TheShardsAreAPartitionOfTheTargets) {
  std::vector<std::string> all;
  for (size_t i = 0; i < kShards; ++i) {
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> shard,
                         Shard(Input(), i, kShards));
    all.insert(all.end(), shard.begin(), shard.end());
  }
  std::vector<std::string> expected;
  for (const std::string &line : Input()) {
    expected.push_back(line.substr(line.find(' ') + 1));
  }
  absl::c_sort(expected);
  absl::c_sort(all);
  EXPECT_THAT(all, ElementsAreArray(expected));
}

TEST_F(ShardTest, ReversedAndDuplicatedInputGivesTheSameShards) {
  std::vector<std::string> input = Input();
  std::vector<std::string> changed(input.rbegin(), input.rend());
  changed.insert(changed.end(), input.begin(), input.end());
  for (size_t i = 0; i < kShards; ++i) {
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> plain,
                         Shard(Input(), i, kShards));
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> other,
                         Shard(changed, i, kShards));
    EXPECT_EQ(plain, other) << "shard " << i << " differs with the input order";
  }
}

TEST_F(ShardTest, OneShardIsEverythingInSizeThenLabelOrder) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> one, Shard(Input(), 0, 1));
  ASSERT_FALSE(one.empty());
  EXPECT_EQ(one.front(), "//a:small_1");
  EXPECT_EQ(one.back(), "//e:enormous_c");
}

// Misuse is refused, not silently a different partition.
TEST_F(ShardTest, MisuseIsRefused) {
  for (const std::vector<std::string> &args :
       std::vector<std::vector<std::string>>{
           {"4", "4"}, {"x", "3"}, {"0", "0"}, {"-1", "3"}, {"1"}}) {
    ASSERT_OK_AND_ASSIGN(Outcome run, Run(Input(), args));
    EXPECT_NE(run.exit_code, 0) << "accepted: " << absl::StrJoin(args, " ");
  }
}

TEST_F(ShardTest, AnUnknownSizeIsRefused) {
  ASSERT_OK_AND_ASSIGN(Outcome run, Run({"huge //x:y"}, {"0", "1"}));
  EXPECT_NE(run.exit_code, 0);
}

}  // namespace
}  // namespace dcfs::script_test
