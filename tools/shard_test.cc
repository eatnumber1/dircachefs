// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of .github/ci/shard.sh: over a canned target list,
// every target is in exactly one shard, the partition is stable (the same for
// any input order and with duplicates), and each size is spread over the
// shards. The programs are SHARD_SH, the script, and SHARD, its C++.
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

using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::HasSubstr;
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

class ShardTest : public ::testing::TestWithParam<const char *> {
 protected:
  void SetUp() override {
    script_ = PathFromEnv(GetParam());
    ASSERT_OK_AND_ASSIGN(dir_, NewDirectory("shard"));
  }

  // The script over `lines` with `args`.
  absl::StatusOr<Outcome> Run(const std::vector<std::string> &lines,
                              const std::vector<std::string> &args,
                              Capture capture = Capture::kOutput) {
    std::string input = absl::StrCat(absl::StrJoin(lines, "\n"), "\n");
    std::string path = absl::StrCat(dir_, "/input");
    RETURN_IF_ERROR(WriteFile(path, input));
    return RunScript(script_, args, {.capture = capture, .stdin_file = path});
  }

  // The lines of shard `i` of `n` over `lines`; the script must succeed.
  absl::StatusOr<std::vector<std::string>> Shard(
      const std::vector<std::string> &lines, size_t i, size_t n) {
    ASSIGN_OR_RETURN(Outcome run, Run(lines, {absl::StrCat(i), absl::StrCat(n)},
                                      Capture::kStdout));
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
TEST_P(ShardTest, EveryShardHasOneOfTheLargeTests) {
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

TEST_P(ShardTest, TheShardsAreAPartitionOfTheTargets) {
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

TEST_P(ShardTest, ReversedAndDuplicatedInputGivesTheSameShards) {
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

TEST_P(ShardTest, OneShardIsEverythingInSizeThenLabelOrder) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> one, Shard(Input(), 0, 1));
  ASSERT_FALSE(one.empty());
  EXPECT_EQ(one.front(), "//a:small_1");
  EXPECT_EQ(one.back(), "//e:enormous_c");
}

// Misuse is refused, not silently a different partition.
// The order is the bytes' (LC_ALL=C), not the locale's: an uppercase label
// before a lowercase one, `_` between them, a label before the longer label it
// is a prefix of; the sizes first. Whole shards are compared.
TEST_P(ShardTest, TheOrderIsTheBytesOrderOfSizeThenLabel) {
  std::vector<std::string> input = {
      "small //a:xy", "small //a:a", "small //a:Z", "small //a:x",
      "medium //a:1", "small //a:_", "small //a:xy"};
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> all, Shard(input, 0, 1));
  EXPECT_THAT(
      all, ElementsAre("//a:Z", "//a:_", "//a:a", "//a:x", "//a:xy", "//a:1"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> first, Shard(input, 0, 2));
  EXPECT_THAT(first, ElementsAre("//a:Z", "//a:a", "//a:xy"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> second, Shard(input, 1, 2));
  EXPECT_THAT(second, ElementsAre("//a:_", "//a:x", "//a:1"));
}

// Misuse is refused with exit status 2 and the usage on standard error, not
// silently a different partition. An argument with a leading zero is refused
// too (the script's `[[ -lt ]]` would read 010 as octal and fail on 08).
TEST_P(ShardTest, MisuseIsRefusedWithStatus2AndTheUsage) {
  for (const std::vector<std::string> &args :
       std::vector<std::vector<std::string>>{{"4", "4"},
                                             {"x", "3"},
                                             {"0", "0"},
                                             {"-1", "3"},
                                             {"1"},
                                             {"0", "1", "2"},
                                             {"01", "3"},
                                             {"0", "03"},
                                             {"00", "1"},
                                             {"", "1"}}) {
    ASSERT_OK_AND_ASSIGN(Outcome run, Run(Input(), args));
    EXPECT_EQ(run.exit_code, 2) << "args: " << absl::StrJoin(args, " ");
    EXPECT_THAT(run.output, HasSubstr("I N   (0 <= I < N, N >= 1)"));
    EXPECT_THAT(run.output, HasSubstr("usage: "));
  }
}

// A line with an unknown size is named on standard error and the status is 1,
// and the other lines are still dealt out.
TEST_P(ShardTest, AnUnknownSizeIsNamedAndTheOthersAreStillDealt) {
  std::vector<std::string> input = {"small //a:1", "huge //x:y", "large //b:2"};
  ASSERT_OK_AND_ASSIGN(Outcome both, Run(input, {"0", "1"}));
  EXPECT_EQ(both.exit_code, 1);
  EXPECT_THAT(both.output,
              HasSubstr("shard.sh: unknown size \"huge\" for //x:y\n"));
  ASSERT_OK_AND_ASSIGN(Outcome out, Run(input, {"0", "1"}, Capture::kStdout));
  EXPECT_EQ(out.exit_code, 1);
  EXPECT_EQ(out.output, "//a:1\n//b:2\n");
}

INSTANTIATE_TEST_SUITE_P(TheScriptAndItsCpp, ShardTest,
                         ::testing::Values("SHARD_SH", "SHARD"));

}  // namespace
}  // namespace dcfs::script_test
