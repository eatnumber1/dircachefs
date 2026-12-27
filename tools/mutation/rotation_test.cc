// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/rotation.h"

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/selection.h"
#include "tools/mutation/test_mutants.h"
#include "tools/script_test.h"

// NOLINTBEGIN(cppcoreguidelines-avoid-magic-numbers): the lines that the
// mutants of a test are on.
namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Ne;
using ::testing::Not;
using ::testing::SizeIs;

using Results = std::vector<MutantResult>;

MutantResult Result(MutantStatus status, int line,
                    MutantLanguage language = MutantLanguage::kCpp) {
  MutantResult result = {
      .planned = TestMutant({.line = line, .before = absl::StrCat("x", line)}),
      .status = status,
      .seconds = 1};
  result.planned.id = line;
  result.planned.language = language;
  return result;
}
MutantResult Killed(int line) { return Result(MutantStatus::kKilled, line); }
MutantResult Survived(int line) {
  return Result(MutantStatus::kSurvived, line);
}

std::vector<PlannedMutant> MutantsOf(const Results &results) {
  std::vector<PlannedMutant> mutants;
  mutants.reserve(results.size());
  for (const MutantResult &result : results) mutants.push_back(result.planned);
  return mutants;
}

class ReadShardsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::string name =
        ::testing::UnitTest::GetInstance()->current_test_info()->name();
    ASSERT_OK_AND_ASSIGN(shards_, ScriptNewDirectory(name));
  }

  void Put(std::string_view name, std::string_view text) {
    ASSERT_THAT(ScriptWriteFile(absl::StrCat(shards_, "/", name), text),
                IsOk());
  }

  // `shard` is LANGUAGE-KofN. `slice` is what it was to do, `list` what it was
  // to do its part of.
  void PutShard(std::string_view shard, const Results &done,
                const Results &slice, const Results &list) {
    std::string stem = absl::StrCat("rotation-", shard);
    Put(absl::StrCat(stem, ".json"), ResultsJson(done));
    Put(absl::StrCat(stem, ".manifest.json"),
        ManifestJson(ManifestOf(MutantsOf(slice), MutantsOf(list))));
  }

  ShardResults Read() {
    constexpr std::array kBoth = {MutantLanguage::kCpp, MutantLanguage::kTla};
    absl::StatusOr<ShardResults> read = ReadShards(shards_, kBoth);
    EXPECT_THAT(read, IsOk());
    return read.ok() ? *read : ShardResults{};
  }

  std::string shards_;
};

TEST_F(ReadShardsTest, FindsNothingWrongWithPartsThatTileTheList) {
  Results list = {Killed(1), Survived(2)};
  PutShard("cpp-1of2", {list[0]}, {list[0]}, list);
  PutShard("cpp-2of2", {list[1]}, {list[1]}, list);
  PutShard("tla-1of1", {}, {}, {});
  Put("other.json", "[");
  ShardResults read = Read();
  EXPECT_THAT(read.problems, IsEmpty());
  EXPECT_THAT(read.results, SizeIs(2));
}

TEST_F(ReadShardsTest, NamesAShardThatNeverStarted) {
  Results list = {Killed(1), Killed(2)};
  PutShard("cpp-1of2", {list[0]}, {list[0]}, list);
  PutShard("tla-1of1", {}, {}, {});
  EXPECT_THAT(Read().problems,
              ElementsAre("cpp shard 2 of 2 never started",
                          "the cpp slices hold 1 of the group's 2 mutants"));
}

// Without its manifest nobody knows what a shard was to do.
TEST_F(ReadShardsTest, AShardWithResultsAloneNeverStarted) {
  Results done = {Killed(1)};
  Put("rotation-cpp-1of1.json", ResultsJson(done));
  PutShard("tla-1of1", {}, {}, {});
  EXPECT_THAT(Read().problems, ElementsAre("cpp shard 1 of 1 never started"));
}

TEST_F(ReadShardsTest, CountsWhatAShardThatWasCutDidNotDo) {
  Results list = {Killed(1), Killed(2)};
  PutShard("cpp-1of1", {list[0]}, list, list);
  // One that died left no results.
  Put("rotation-tla-1of1.manifest.json",
      ManifestJson(ManifestOf(MutantsOf({list[0]}), MutantsOf({list[0]}))));
  EXPECT_THAT(Read().problems,
              ElementsAre("cpp shard 1 of 1 is missing 1 of its 2 mutants",
                          "tla shard 1 of 1 is missing 1 of its 1 mutants"));
}

// Each part looks complete, but the parts are not of one list.
TEST_F(ReadShardsTest, RefusesPartsOfDifferentLists) {
  PutShard("cpp-1of2", {Killed(1)}, {Killed(1)}, {Killed(1), Killed(2)});
  PutShard("cpp-2of2", {Killed(2)}, {Killed(2)}, {Killed(1), Killed(3)});
  PutShard("tla-1of1", {}, {}, {});
  EXPECT_THAT(Read().problems,
              ElementsAre(HasSubstr("disagree on the group's list")));
  PutShard("cpp-2of2", {Killed(2)}, {Killed(2)}, {Killed(2)});
  EXPECT_THAT(Read().problems,
              ElementsAre(HasSubstr("disagree on the group's list")));
}

TEST_F(ReadShardsTest, RefusesAMutantInTwoParts) {
  Results list = {Killed(1), Killed(2)};
  PutShard("cpp-1of2", {list[0]}, {list[0]}, list);
  PutShard("cpp-2of2", {list[0]}, {list[0]}, list);
  PutShard("tla-1of1", {}, {}, {});
  EXPECT_THAT(Read().problems,
              ElementsAre("1 cpp mutants are in two slices",
                          "the cpp slices hold 1 of the group's 2 mutants"));
}

TEST_F(ReadShardsTest, NamesALanguageWithoutAShard) {
  PutShard("cpp-1of1", {Killed(1)}, {Killed(1)}, {Killed(1)});
  EXPECT_THAT(Read().problems, ElementsAre("no shard of tla reported at all"));
}

TEST_F(ReadShardsTest, RefusesShardsOfTwoNumbers) {
  PutShard("cpp-1of1", {}, {}, {});
  PutShard("cpp-1of2", {}, {}, {});
  PutShard("tla-1of1", {}, {}, {});
  EXPECT_THAT(Read().problems,
              ElementsAre("the cpp shards disagree on their number: 1, 2"));
}

TEST_F(ReadShardsTest, CountsTheErrorsOfTheTools) {
  Results list = {Result(MutantStatus::kError, 1)};
  PutShard("cpp-1of1", list, list, list);
  PutShard("tla-1of1", {}, {}, {});
  EXPECT_THAT(Read().problems,
              ElementsAre("1 mutants ended in a tooling error"));
}

TEST_F(ReadShardsTest, RefusesAFileThatIsNotWhatItsNameSays) {
  constexpr std::array kCpp = {MutantLanguage::kCpp};
  std::string manifest = "rotation-cpp-1of1.manifest.json";
  std::string result = "rotation-cpp-1of1.json";
  Put(manifest, "[");
  EXPECT_THAT(ReadShards(shards_, kCpp), Not(IsOk()));
  Results list = {Killed(1)};
  PutShard("cpp-1of1", list, list, list);
  Put(result, "[");
  EXPECT_THAT(ReadShards(shards_, kCpp), Not(IsOk()));
}

TEST_F(ReadShardsTest, RefusesADirectoryWithTheNameOfAFile) {
  constexpr std::array kCpp = {MutantLanguage::kCpp};
  std::string stem = absl::StrCat(shards_, "/rotation-cpp-1of1");
  ASSERT_THAT(MakeDirectory(absl::StrCat(stem, ".json")), IsOk());
  Put("rotation-cpp-1of1.manifest.json", ManifestJson(ManifestOf({}, {})));
  EXPECT_THAT(ReadShards(shards_, kCpp), Not(IsOk()));
  constexpr std::array kTla = {MutantLanguage::kTla};
  ASSERT_THAT(
      MakeDirectory(absl::StrCat(shards_, "/rotation-tla-1of1.manifest.json")),
      IsOk());
  EXPECT_THAT(ReadShards(shards_, kTla), Not(IsOk()));
}

TEST(ManifestTest, RefusesWhatIsNoManifest) {
  constexpr std::string_view kRest =
      R"js("group_size": 1, "group_digest": "d"})js";
  for (const std::string &json :
       {std::string("["), std::string("{}"),
        std::string(R"js({"mutants": []})js"),
        std::string(R"js({"mutants": [], "group_size": 1})js"),
        absl::StrCat(R"js({"mutants": [[1, "k", 1]], )js", kRest),
        absl::StrCat(R"js({"mutants": [["cpp"]], )js", kRest),
        absl::StrCat(R"js({"mutants": [["cpp", "k"]], )js", kRest)}) {
    EXPECT_THAT(ParseManifest(json), Not(IsOk())) << json;
  }
}

TEST(ManifestTest, ReadsBackWhatItWrote) {
  std::vector<PlannedMutant> mutants = MutantsOf({Killed(1), Killed(2)});
  ShardManifest manifest = ManifestOf(mutants, mutants);
  EXPECT_THAT(manifest.mutants,
              ElementsAre(IdentityOf(mutants[0]), IdentityOf(mutants[1])));
  EXPECT_EQ(manifest.list_size, size_t{2});
  ASSERT_OK_AND_ASSIGN(ShardManifest read,
                       ParseManifest(ManifestJson(manifest)));
  EXPECT_EQ(read, manifest);
  EXPECT_FALSE(ParseManifest("{}").ok());
  EXPECT_FALSE(ParseManifest(R"js({"mutants": [["c", "k", 1]],
                                   "group_size": 1, "group_digest": ""})js")
                   .ok());
}

TEST(ManifestTest, TheDigestFollowsTheOrderAndThePlaces) {
  std::vector<PlannedMutant> list = MutantsOf({Killed(1), Killed(2)});
  std::string digest = ManifestOf({}, list).list_digest;
  std::vector<PlannedMutant> other = {list[1], list[0]};
  EXPECT_THAT(ManifestOf({}, other).list_digest, Ne(digest));
  other = list;
  ++other[0].mutant.start;
  EXPECT_THAT(ManifestOf({}, other).list_digest, Ne(digest));
}

constexpr PartOf kSecondOfSeven = {.part = 2, .count = 7};

// The parts of the report under each heading `####`, with the lines of it.
std::vector<std::string> Lists(std::string_view report) {
  std::vector<std::string> lists =
      absl::StrSplit(report, absl::ByString("\n#### "));
  lists.erase(lists.begin());
  return lists;
}

TEST(RotationReportTest, TellsNewSurvivorsFromStandingOnesAndThoseGone) {
  ShardResults shards = {.results = {Survived(1), Survived(2), Killed(3)}};
  Results previous = {Survived(1), Survived(3), Survived(4)};
  std::string report = RotationReport({.group = kSecondOfSeven,
                                       .shards = shards,
                                       .previous = previous,
                                       .previous_label = "2026-12-01",
                                       .groups_with_results = 3});
  EXPECT_THAT(report, AllOf(HasSubstr("## Mutation rotation: group 2 of 7\n"),
                            HasSubstr("### Against the last run of group 2 "
                                      "(2026-12-01)\n"),
                            HasSubstr("candidates, not gaps"),
                            HasSubstr("The badge rests on 3 of 7 groups.\n"),
                            Not(HasSubstr("red"))));
  EXPECT_THAT(
      Lists(report),
      ElementsAre(AllOf(HasSubstr("New survivors (1)"),
                        HasSubstr("- SURVIVOR dcfs/a.cc:2 in f")),
                  AllOf(HasSubstr("Survivors gone (2)"),
                        HasSubstr("dcfs/a.cc:3"), HasSubstr("dcfs/a.cc:4")),
                  HasSubstr("Standing survivors: 1\n")));
}

TEST(RotationReportTest, SaysThatThereIsNoEarlierRun) {
  ShardResults shards = {.results = {Survived(1)}};
  EXPECT_THAT(
      RotationReport({.group = kSecondOfSeven, .shards = shards}),
      AllOf(HasSubstr("No earlier completed run of group 2 has an artifact"),
            HasSubstr("#### New survivors (1)")));
  Results previous = {Survived(1)};
  EXPECT_THAT(
      RotationReport(
          {.group = kSecondOfSeven, .shards = shards, .previous = previous}),
      HasSubstr("(date unknown)"));
}

TEST(RotationReportTest, DoesNotCompareAnIncompleteRun) {
  ShardResults shards = {.results = {Survived(1)}, .problems = {"a problem"}};
  Results previous = {Survived(2)};
  EXPECT_THAT(
      RotationReport(
          {.group = kSecondOfSeven, .shards = shards, .previous = previous}),
      AllOf(HasSubstr("**Incomplete, so this run is red:**\n\n"
                      "- a problem\n"),
            HasSubstr("Not compared"), HasSubstr("#### New survivors (0)"),
            HasSubstr("#### Survivors gone (0)")));
}

TEST(ReadGroupsTest, ReadsTheGroupsThatHaveResults) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("groups"));
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(directory, "/2/group.json"),
                              ResultsJson(Results{Killed(1)})),
              IsOk());
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(directory, "/3/other"), ""), IsOk());
  ASSERT_OK_AND_ASSIGN(GroupResults groups, ReadGroups(directory, 7));
  ASSERT_THAT(groups, SizeIs(1));
  EXPECT_THAT(groups[2], SizeIs(1));
}

TEST(ReadGroupsTest, RefusesResultsThatAreNone) {
  ASSERT_OK_AND_ASSIGN(std::string groups, ScriptNewDirectory("bad_groups"));
  ASSERT_THAT(MakeDirectory(absl::StrCat(groups, "/1")), IsOk());
  std::string file = absl::StrCat(groups, "/1/group.json");
  ASSERT_THAT(ScriptWriteFile(file, "["), IsOk());
  EXPECT_THAT(ReadGroups(groups, 1), Not(IsOk()));
  ASSERT_THAT(MakeDirectory(absl::StrCat(groups, "/2")), IsOk());
  ASSERT_THAT(ScriptWriteFile(file, "[]"), IsOk());
  ASSERT_THAT(MakeDirectory(absl::StrCat(groups, "/2/group.json")), IsOk());
  EXPECT_THAT(ReadGroups(groups, 2), Not(IsOk()));
}

TEST(BadgeInputTest, CountsTheCppOfEveryGroup) {
  GroupResults groups;
  groups[1] = {Killed(1), Survived(2)};
  groups[2] = {Killed(1),
               Result(MutantStatus::kSurvived, 5, MutantLanguage::kTla)};
  EXPECT_THAT(BadgeInput(groups, 7),
              testing::Optional(
                  AllOf(HasSubstr("| **all** | 2 | 1 | 0 | 0 | 0 | 0 | 3 |"),
                        HasSubstr("Rests on 2 of 7 groups: 1, 2."))));
  groups.erase(1);
  groups[2].erase(groups[2].begin());
  EXPECT_EQ(BadgeInput(groups, 7), std::nullopt);
}

}  // namespace
}  // namespace dcfs
// NOLINTEND(cppcoreguidelines-avoid-magic-numbers)
