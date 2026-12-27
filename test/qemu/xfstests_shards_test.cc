// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Holds the xfstests targets of BUILD.bazel to the tests they are for: each
// test is in one shard, whose number Starlark works out as the guest does, and
// one that is told to be in no shard has a guest of its own on each file
// system. The environment has BUILD's lists and what its rules were given.
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/xfstests_lists.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {
namespace {

using ::testing::Each;
using ::testing::HasSubstr;
using ::testing::IsSupersetOf;
using ::testing::Not;
using ::testing::SizeIs;
using ::testing::StartsWith;

std::vector<std::string> Words(const std::string &variable, char separator) {
  return absl::StrSplit(TestEnvironmentValue(variable), separator,
                        absl::SkipEmpty());
}

int ShardCount() {
  int count = 0;
  EXPECT_TRUE(
      absl::SimpleAtoi(TestEnvironmentValue("XFSTESTS_SHARD_COUNT"), &count));
  return count;
}

// generic/001 to generic/800.
std::vector<std::string> Ids() {
  constexpr int kTests = 800;
  std::vector<std::string> ids;
  for (int n = 1; n <= kTests; ++n) {
    ids.push_back(absl::StrFormat("generic/%03d", n));
  }
  return ids;
}

// The shard of each of `ids`; a test that is in two fails.
absl::btree_map<std::string, int> Shards(const std::vector<std::string> &ids) {
  absl::btree_map<std::string, int> shards;
  int count = ShardCount();
  for (int shard = 1; shard <= count; ++shard) {
    absl::StatusOr<std::vector<std::string>> in_shard =
        XfstestsShard(ids, shard, count);
    if (!in_shard.ok()) {
      ADD_FAILURE() << "shard " << shard << ": " << in_shard.status();
      continue;
    }
    for (const std::string &id : *in_shard) {
      EXPECT_TRUE(shards.emplace(id, shard).second) << id;
    }
  }
  return shards;
}

TEST(XfstestsShardsTest, EachTestIsInOneShardAndTheShardsAreAlike) {
  std::vector<std::string> ids = Ids();
  absl::btree_map<std::string, int> shards = Shards(ids);
  EXPECT_THAT(shards, SizeIs(ids.size()));
  absl::btree_map<int, int> sizes;
  for (const auto &[id, shard] : shards) ++sizes[shard];
  EXPECT_THAT(sizes, SizeIs(static_cast<size_t>(ShardCount())));
  for (const auto &[shard, size] : sizes) {
    EXPECT_GE(size, 30) << "shard " << shard;
    EXPECT_LE(size, 50) << "shard " << shard;
  }
}

// The times and the reasons that BUILD gives for a shard are of the tests that
// were in it.
TEST(XfstestsShardsTest, PinnedShards) {
  absl::btree_map<std::string, int> shards = Shards(Ids());
  ASSERT_EQ(ShardCount(), 23);
  EXPECT_EQ(shards.at("generic/001"), 6);
  EXPECT_EQ(shards.at("generic/130"), 1);
  EXPECT_EQ(shards.at("generic/364"), 19);
  EXPECT_EQ(shards.at("generic/800"), 11);
}

// h = 31 * h + byte makes the hashes of two ids that differ in a few digits
// differ by a product of small numbers (generic/611 and generic/251 by
// 3720 = 60 * 62), so they share a shard for every count that divides it (20,
// 24, 30, 40, 60). A prime count shares one only where the hashes differ by a
// multiple of the prime itself.
TEST(XfstestsShardsTest, TheCountIsPrimeSoThatLongTestsDoNotMeet) {
  int count = ShardCount();
  ASSERT_GT(count, 1);
  for (int divisor = 2; divisor * divisor <= count; ++divisor) {
    EXPECT_NE(count % divisor, 0)
        << count << " is " << divisor << " times more";
  }
  // These run 600 to 760 s each on btrfs.
  absl::btree_map<std::string, int> shards = Shards(Ids());
  EXPECT_NE(shards.at("generic/585"), shards.at("generic/611"));
  EXPECT_NE(shards.at("generic/585"), shards.at("generic/251"));
  EXPECT_NE(shards.at("generic/611"), shards.at("generic/251"));
}

// BUILD picks the shard that gets a second CPU (generic/650's) with the hash
// in Starlark (xfstests.bzl): its answers are "id=shard" words.
TEST(XfstestsShardsTest, TheStarlarkHashAgrees) {
  absl::btree_map<std::string, int> shards = Shards(Ids());
  std::vector<std::string> words = Words("XFSTESTS_STARLARK_SHARDS", ' ');
  EXPECT_THAT(words, SizeIs(400));
  for (const std::string &word : words) {
    std::string id = word.substr(0, word.find('='));
    EXPECT_EQ(word, absl::StrCat(id, "=", shards.at(id)));
  }
}

TEST(XfstestsShardsTest, AddingOrRemovingATestMovesNoOther) {
  std::vector<std::string> ids = Ids();
  absl::btree_map<std::string, int> all = Shards(ids);
  std::erase(ids, "generic/400");
  ids.emplace_back("generic/801");
  absl::btree_map<std::string, int> changed = Shards(ids);
  EXPECT_EQ(changed.at("generic/801"), 12);
  changed.erase("generic/801");
  all.erase("generic/400");
  EXPECT_EQ(changed, all);
}

// The name of the target of the test `id` alone, with `prefix` before its name.
std::string TargetOf(std::string_view prefix, std::string_view id,
                     std::string_view fstype) {
  return absl::StrCat(prefix, absl::StrReplaceAll(id, {{"/", "_"}}), "_test_",
                      fstype);
}

// The native shards run every test: what takes long through dcfs is no matter
// of theirs.
TEST(XfstestsHeavyTest, TheShardsAreToldWhichTestsAreHeavy) {
  std::string flag =
      absl::StrCat("xfstests_heavy=", TestEnvironmentValue("XFSTESTS_HEAVY"));
  EXPECT_THAT(Words("XFSTESTS_HEAVY", ','), Each(StartsWith("generic/")));
  EXPECT_THAT(TestEnvironmentValue("XFSTESTS_SHARD_CMDLINE"), HasSubstr(flag));
  std::string native = TestEnvironmentValue("XFSTESTS_NATIVE_SHARD_CMDLINE");
  EXPECT_THAT(native, HasSubstr("xfstests_native=1"));
  EXPECT_THAT(native, Not(HasSubstr("xfstests_heavy")));
}

// A heavy test with no guest would run nowhere. BUILD says where one is absent,
// and which run on ext4 without a journal in a submission: those have a guest
// on ext4 with one besides, at night.
TEST(XfstestsHeavyTest, EachHeavyTestHasAGuestOnEachFileSystem) {
  std::vector<std::string> heavy = Words("XFSTESTS_HEAVY", ',');
  ASSERT_THAT(heavy, Not(testing::IsEmpty()));
  std::vector<std::string> absent = Words("XFSTESTS_HEAVY_ABSENT", ' ');
  std::vector<std::string> moved = Words("XFSTESTS_HEAVY_MOVED", ' ');
  std::vector<std::string> expected;
  for (const std::string &id : heavy) {
    for (std::string_view fstype : {"ext4", "xfs", "btrfs"}) {
      if (!absl::c_linear_search(absent, absl::StrCat(id, ":", fstype))) {
        expected.push_back(TargetOf("xfstests_", id, fstype));
      }
    }
    if (absl::c_linear_search(moved, id)) {
      expected.push_back(TargetOf("xfstests_", id, "ext4_journal"));
    }
  }
  EXPECT_THAT(Words("XFSTESTS_ONE_CASE_TARGETS", ' '),
              testing::UnorderedElementsAreArray(expected));
}

// Measured (cached results at main c30e70b5a, 2026-12-14): generic/616 761 to
// 1,731 s, 208 about 203 s, 112 130 to 186 s, 617 141 to 177 s and 323 122 to
// 123 s; generic/551 was 1,457 s of a btrfs shard.
TEST(XfstestsHeavyTest, TheTestsOverTwoMinutesAreHeavy) {
  EXPECT_THAT(Words("XFSTESTS_HEAVY", ','),
              IsSupersetOf({"generic/112", "generic/208", "generic/323",
                            "generic/551", "generic/616", "generic/617"}));
}

// The slow tests that have a guest of their own on the UML kernel.
TEST(XfstestsUmlOwnTest, AreInNoSlowShardAndHaveBothTargetsOnEachFileSystem) {
  EXPECT_THAT(
      TestEnvironmentValue("XFSTESTS_SLOW_SHARD_CMDLINE"),
      HasSubstr(absl::StrCat("xfstests_heavy=",
                             TestEnvironmentValue("XFSTESTS_UML_OWN"))));
  std::vector<std::string> own = Words("XFSTESTS_UML_OWN", ',');
  ASSERT_THAT(own, Not(testing::IsEmpty()));
  std::vector<std::string> expected;
  for (const std::string &id : own) {
    EXPECT_THAT(id, StartsWith("generic/"));
    for (std::string_view fstype : {"ext4", "xfs", "btrfs"}) {
      std::string target = TargetOf("xfstests_slow_", id, fstype);
      expected.push_back(target);
      expected.push_back(target + "_uml");
    }
  }
  EXPECT_THAT(Words("XFSTESTS_UML_OWN_TARGETS", ' '),
              testing::UnorderedElementsAreArray(expected));
}

// The QEMU target of such a test only bears its row of test_needs.txt: the
// test cannot finish in a QEMU guest, so a run of that target by name must fail
// at once, as incompatible with the platform. Its constraint is that and no
// condition (a tuple, not a select: qemu_test's uml_only). Bazel shows a list
// that is a select as an unconditional one, which the UML guest must not have.
TEST(XfstestsUmlOwnTest, TheQemuTargetIsNeverRunnable) {
  constexpr std::string_view kNever = "(\"@@platforms//:incompatible\",)";
  EXPECT_EQ(TestEnvironmentValue("XFSTESTS_UML_OWN_QEMU_COMPATIBLE"), kNever);
  std::string uml = TestEnvironmentValue("XFSTESTS_UML_OWN_UML_COMPATIBLE");
  EXPECT_NE(uml, kNever);
  EXPECT_THAT(uml,
              Not(HasSubstr(absl::StrCat(
                  "select({Label(\"//conditions:default\"): ", kNever, "})"))));
}

// They boot the daemon that checks itself and require its counters
// (cost_report fails a guest without them: cost_line_test).
TEST(XfstestsUmlOwnTest, BootTheCheckingDaemon) {
  ASSERT_OK_AND_ASSIGN(
      std::string build,
      ReadFileToString(TestEnvironmentValue("XFSTESTS_BUILD")));
  size_t target = build.find("name = \"xfstests_slow_%s_test_%s\"");
  ASSERT_NE(target, std::string::npos);
  std::string rule =
      build.substr(target, build.find("for test_id", target) - target);
  EXPECT_THAT(rule, HasSubstr("checked_dcfs = True"));
  EXPECT_THAT(rule, HasSubstr("dcfs_counters=required"));
}

}  // namespace
}  // namespace dcfs
