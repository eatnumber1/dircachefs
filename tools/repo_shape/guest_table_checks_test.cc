// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/guest_table_checks.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "groundrules/refusal_testonly.h"
#include "gtest/gtest.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;
using ::testing::StartsWith;

// What the check says where every file system has four slow tests, and xfs two
// more.
std::vector<std::string> Shards(std::string_view table) {
  return TextsOfRealRules(XfstestsSlowShards(
      SourceTree({{"test/qemu/BUILD.bazel", std::string(table)},
                  {"test/qemu/guest/xfstests.slow",
                   "# by cost\ngeneric/476 heavy\ngeneric/127 heavy\n"
                   "generic/409 light\ngeneric/410 light\n"},
                  {"test/qemu/guest/xfstests.ext4.slow", "# empty\n"},
                  {"test/qemu/guest/xfstests.xfs.slow",
                   "generic/344 light\ngeneric/761 heavier\n"}})));
}

std::string ShardTable(int xfs) {
  return absl::StrCat(
      "XFSTESTS_SLOW_SHARDS = {\n    \"ext4\": 2,\n    \"xfs\": ", xfs,
      ",\n    \"btrfs\": 2,\n}\n");
}

TEST(XfstestsSlowShards, WantsAShardForEachTwoTests) {
  constexpr int kWanted = 3;
  EXPECT_THAT(Shards(ShardTable(kWanted)), IsEmpty());
  EXPECT_THAT(Shards(ShardTable(kWanted - 1)),
              ElementsAre(StartsWith(
                  "test/qemu/BUILD.bazel: has 2 slow shards for xfs, not 3")));
  EXPECT_THAT(Shards(ShardTable(kWanted + 1)),
              ElementsAre(StartsWith(
                  "test/qemu/BUILD.bazel: has 4 slow shards for xfs, not 3")));
}

TEST(XfstestsSlowShards, WantsTheTable) { EXPECT_THAT(Shards(""), SizeIs(3)); }

struct Tables {
  std::string_view limits =
      R"(    "//a:fast_test": ("short", 9, 3.0, 10.0, "2026-12-20", "plain"),)";
  std::string_view unmeasured = R"(    "//a:new_test",)";
  std::string_view listed = "//a:new_test";
};

std::vector<std::string> Limits(const Tables &tables) {
  return TextsOfRealRules(GuestLimitTable(SourceTree(
      {{"test/qemu/guest_limits.bzl",
        absl::StrCat("GUEST_LIMITS = {\n    # by label\n\n", tables.limits,
                     "\n}\n\nUNMEASURED = [\n", tables.unmeasured, "\n]\n")},
       {"test/qemu/guest_limits_unmeasured.txt",
        absl::StrCat("# known\n", tables.listed, "\n")}})));
}

TEST(GuestLimitTable, TakesTablesThatAgree) {
  EXPECT_THAT(Limits({}), IsEmpty());
}

TEST(GuestLimitTable, WantsTheListToHaveWhatIsUnmeasured) {
  EXPECT_THAT(Limits({.listed = ""}),
              ElementsAre(StartsWith("test/qemu/guest_limits.bzl: has "
                                     "//a:new_test in UNMEASURED, and it is "
                                     "not in")));
  EXPECT_THAT(Limits({.listed = "//a:new_test\n//a:gone_test"}),
              ElementsAre(StartsWith("test/qemu/guest_limits_unmeasured.txt: "
                                     "lists //a:gone_test")));
}

TEST(GuestLimitTable, RefusesALabelInBothTables) {
  EXPECT_THAT(Limits({.unmeasured = R"(    "//a:fast_test",)",
                      .listed = "//a:fast_test"}),
              ElementsAre(HasSubstr("has //a:fast_test in GUEST_LIMITS and in "
                                    "UNMEASURED")));
}

TEST(GuestLimitTable, WantsAClassOfTwiceTheLongestRun) {
  for (std::string_view row :
       {R"(    "//a:t": ("short", 9, 3.0, 22.5, "2026-12-20", "ubsan"),)",
        R"(    "//a:t": ("moderate", 9, 3, 120, "2026-12-20", "asan"),)",
        R"(    "//a:t": ("long", 9, 3.0, 420.0, "2026-12-20", "msan"),)",
        R"(    "//a:t": ("long", 9, 3.0, 420.0, "x", "tsan"),)",
        R"(    "//a:t": ("eternal", 9, 3.0, 1770.0, "x", "coverage"),)"}) {
    EXPECT_THAT(Limits({.limits = row}), IsEmpty()) << row;
  }
  EXPECT_THAT(
      Limits(
          {.limits = R"(    "//a:t": ("short", 9, 3.0, 22.6, "x", "asan"),)"}),
      ElementsAre(AllOf(HasSubstr("the class short for //a:t"),
                        HasSubstr("its guest 45 s"), HasSubstr("22.6 s"))));
  EXPECT_THAT(
      Limits({.limits =
                  R"(    "//a:t": ("moderate", 9, 3.0, 130.0, "x", "asan"),)"}),
      ElementsAre(HasSubstr("its guest 240 s")));
}

TEST(GuestLimitTable, RefusesABuildAndAClassThatDoNotExist) {
  EXPECT_THAT(
      Limits(
          {.limits = R"(    "//a:t": ("short", 9, 3.0, 9.0, "x", "rtsan"),)"}),
      ElementsAre(HasSubstr("has the build rtsan for //a:t")));
  EXPECT_THAT(
      Limits(
          {.limits = R"(    "//a:t": ("forever", 9, 3.0, 9.0, "x", "asan"),)"}),
      ElementsAre(HasSubstr("has the class forever for //a:t")));
}

TEST(GuestLimitTable, RefusesARowOfAnotherForm) {
  for (std::string_view row :
       {R"(    "//a:t": ("short", 9, 3.0, 9.0, "x"),)",
        R"(    "//a:t": ("short", 9, 3.0, 9.0, "x", "asan"),  # slower)",
        R"(    "//a:t":("short", 9, 3.0, 9.0, "x", "asan"),)",
        R"(    "//a:t": ("short", 9, 3.0, 9.0.1, "x", "asan"),)"}) {
    EXPECT_THAT(
        Limits({.limits = row}),
        ElementsAre(AllOf(HasSubstr("is not of the form"), HasSubstr("//a:t"))))
        << row;
  }
  EXPECT_THAT(Limits({.limits = "    \"//a:t\": (\"short\", 9,\n        3.0, "
                                "9.0, \"x\", \"asan\"),"}),
              SizeIs(2));
}

}  // namespace
}  // namespace dcfs
