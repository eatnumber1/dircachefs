// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/reach.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/types/optional_ref.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

// NOLINTBEGIN(cppcoreguidelines-avoid-magic-numbers): the lines of the
// coverage files beside them.
namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Optional;
using ::testing::Pair;
using ::testing::SizeIs;

// A coverage.dat of a line of `file` with one condition, whose sides were taken
// so many times.
std::string Condition(std::string_view file, int line,
                      std::string_view true_side, std::string_view false_side,
                      std::string_view ran) {
  return absl::StrCat("SF:", file, "\nDA:", line, ",", ran, "\nBRDA:", line,
                      ",0,0,", true_side, "\nBRDA:", line, ",0,1,", false_side,
                      "\nend_of_record\n");
}
std::string Line(std::string_view file, int line, int ran) {
  return absl::StrCat("SF:", file, "\nDA:", line, ",", ran,
                      "\nend_of_record\n");
}

struct TestRun {
  // The run's tests, with their status.
  absl::btree_map<std::string, std::string> tests;
  absl::btree_map<std::string, std::string> files;
  std::vector<std::string> notes = {};
};

// A test that passed, with its coverage.dat.
void AddTest(TestRun &run, const std::string &label, std::string lcov) {
  run.tests[label] = "PASSED";
  run.files[label] = std::move(lcov);
}

// The tree has dcfs/a.cc of ten lines.
ReachTable TableOf(TestRun &run) {
  auto lcov = [&](std::string_view label) -> std::optional<std::string> {
    auto found = run.files.find(label);
    if (found == run.files.end()) return std::nullopt;
    return found->second;
  };
  auto line_count = [](std::string_view file) -> std::optional<int> {
    constexpr int kLines = 10;
    if (file != "dcfs/a.cc") return std::nullopt;
    return kLines;
  };
  return MakeReachTable(run.tests, {.lcov = lcov, .line_count = line_count},
                        run.notes);
}

// The tests at the indexes.
std::vector<std::string> Named(
    const ReachTable &table,
    absl::optional_ref<const std::vector<size_t>> side) {
  std::vector<std::string> names;
  if (!side.has_value()) return {"no branch records"};
  names.reserve(side->size());
  for (size_t index : *side) names.push_back(table.tests.at(index));
  return names;
}

TEST(MakeReachTableTest, NamesTheTestsThatSawEachSide) {
  TestRun run;
  AddTest(run, "//t:a", Condition("dcfs/a.cc", 3, "5", "0", "5"));
  AddTest(run, "//t:b", Condition("dcfs/a.cc", 3, "-", "2", "2"));
  AddTest(run, "//t:c",
          absl::StrCat(Condition("dcfs/a.cc", 3, "-", "-", "0"),
                       Line("dcfs/a.cc", 1, 1)));
  ReachTable table = TableOf(run);
  const ReachedLine &line = table.lines.at("dcfs/a.cc:3");
  EXPECT_THAT(Named(table, line.true_side), ElementsAre("//t:a"));
  EXPECT_THAT(Named(table, line.false_side), ElementsAre("//t:b"));
  EXPECT_THAT(Named(table, line.ran), ElementsAre("//t:a", "//t:b"));
}

TEST(MakeReachTableTest, ALineOfTwoConditionsHasTheUnion) {
  TestRun run;
  AddTest(run, "//t:a",
          "SF:dcfs/a.cc\nDA:4,1\nBRDA:4,0,0,1\nBRDA:4,0,1,0\nBRDA:4,1,2,0\n"
          "BRDA:4,1,3,7\nend_of_record\n");
  // The file is there twice.
  AddTest(run, "//t:b",
          absl::StrCat(Condition("dcfs/a.cc", 4, "1", "0", "1"),
                       Condition("dcfs/a.cc", 4, "0", "3", "3")));
  ReachTable table = TableOf(run);
  const ReachedLine &line = table.lines.at("dcfs/a.cc:4");
  EXPECT_THAT(Named(table, line.true_side), ElementsAre("//t:a", "//t:b"));
  EXPECT_THAT(Named(table, line.false_side), ElementsAre("//t:a", "//t:b"));
}

TEST(MakeReachTableTest, ALineWithoutBranchesHasOnlyThoseThatRanIt) {
  TestRun run;
  AddTest(run, "//t:a", Line("dcfs/a.cc", 5, 1));
  ReachTable table = TableOf(run);
  const ReachedLine &line = table.lines.at("dcfs/a.cc:5");
  EXPECT_EQ(line.true_side, std::nullopt);
  EXPECT_EQ(line.false_side, std::nullopt);
  EXPECT_THAT(Named(table, line.ran), ElementsAre("//t:a"));
}

TEST(MakeReachTableTest, NeverReadsATestThatTheRunDidNotName) {
  TestRun run;
  AddTest(run, "//t:a", Condition("dcfs/a.cc", 3, "1", "0", "1"));
  run.files["//t:old"] = Condition("dcfs/a.cc", 3, "9", "9", "9");
  ReachTable table = TableOf(run);
  EXPECT_THAT(table.tests, ElementsAre("//t:a"));
  EXPECT_THAT(table.unknown, IsEmpty());
}

TEST(MakeReachTableTest, ATestWhoseLinesAreOfAnotherTreeIsUnknown) {
  TestRun run;
  AddTest(run, "//t:a", Condition("dcfs/a.cc", 3, "1", "0", "1"));
  AddTest(run, "//t:gone", Line("dcfs/removed.cc", 1, 1));
  AddTest(run, "//t:stale", Condition("dcfs/a.cc", 40, "1", "1", "1"));
  ReachTable table = TableOf(run);
  EXPECT_THAT(table.tests, ElementsAre("//t:a"));
  EXPECT_THAT(table.unknown, ElementsAre("//t:gone", "//t:stale"));
  EXPECT_THAT(run.notes, Contains(HasSubstr("//t:stale")));
}

TEST(MakeReachTableTest, ATestWithARecordThatIsNoneIsUnknown) {
  TestRun run;
  for (std::string_view record :
       {"DA:x,1", "DA:3", "BRDA:3,0,1", "BRDA:3,0,x,1", "BRDA:99,0,1,1"}) {
    AddTest(run, absl::StrCat("//t:", record),
            absl::StrCat("SF:dcfs/a.cc\n", record, "\nend_of_record\n"));
  }
  ReachTable table = TableOf(run);
  EXPECT_THAT(table.tests, IsEmpty());
  EXPECT_THAT(table.unknown, SizeIs(5));
  EXPECT_THAT(run.notes, SizeIs(5));
}

TEST(MakeReachTableTest, ATestThatPassedInTheEndCounts) {
  TestRun run;
  AddTest(run, "//t:a", Line("dcfs/a.cc", 5, 1));
  AddTest(run, "//t:b", Line("dcfs/a.cc", 5, 1));
  run.tests["//t:a"] = "FLAKY";
  run.tests["//t:b"] = "FAILED";
  ReachTable table = TableOf(run);
  EXPECT_THAT(table.tests, ElementsAre("//t:a"));
  EXPECT_THAT(table.unknown, ElementsAre("//t:b"));
}

TEST(MakeReachTableTest, ATestWithoutAUsableFileIsUnknown) {
  TestRun run;
  AddTest(run, "//t:a", Condition("dcfs/a.cc", 3, "1", "0", "1"));
  AddTest(run, "//t:nothing_ran", Condition("dcfs/a.cc", 3, "-", "-", "0"));
  AddTest(run, "//t:other_files", Line("tools/x.cc", 1, 1));
  AddTest(run, "//t:skipped", Line("dcfs/a.cc", 3, 1));
  run.tests["//t:skipped"] = "NO_STATUS";
  // Or a sharded test, which has a file for each shard.
  run.tests["//t:no_file"] = "PASSED";
  ReachTable table = TableOf(run);
  EXPECT_THAT(table.tests, ElementsAre("//t:a"));
  EXPECT_THAT(table.unknown, ElementsAre("//t:no_file", "//t:nothing_ran",
                                         "//t:other_files", "//t:skipped"));
}

TEST(MakeReachTableTest, AUmlTwinHasTheLinesOfItsQemuTarget) {
  TestRun run;
  AddTest(run, "//test/qemu:m_test", Condition("dcfs/a.cc", 3, "1", "0", "1"));
  run.tests["//test/qemu:m_test_uml"] = "PASSED";
  ReachTable table = TableOf(run);
  EXPECT_THAT(Named(table, table.lines.at("dcfs/a.cc:3").true_side),
              ElementsAre("//test/qemu:m_test", "//test/qemu:m_test_uml"));
  EXPECT_THAT(table.unknown, IsEmpty());
}

// The other events hold the command line.
TEST(TestsOfRunTest, ReadsNothingButTheSummariesOfTests) {
  EXPECT_THAT(TestsOfRun("{\"started\": {\"command\": \"SECRET\"}}\n"
                         "{\"id\": {\"testSummary\": {\"label\": \"//t:a\"}}, "
                         "\"testSummary\": {\"overallStatus\": \"PASSED\"}}\n"
                         "{\"id\": {\"testSummary\": {\"label\": \"//t:b\"}}, "
                         "\"testSummary\": {\"overallStatus\": \"FAILED\"}}\n"
                         "not json SECRET\n"),
              ElementsAre(Pair("//t:a", "PASSED"), Pair("//t:b", "FAILED")));
}

TEST(ReachJsonTest, ReadsBackWhatItWrote) {
  TestRun run;
  AddTest(run, "//t:a",
          absl::StrCat(Condition("dcfs/a.cc", 3, "1", "0", "1"),
                       Line("dcfs/a.cc", 5, 1)));
  run.tests["//t:none"] = "PASSED";
  ReachTable table = TableOf(run);
  ASSERT_OK_AND_ASSIGN(ReachTable read, ParseReach(ReachJson(table)));
  EXPECT_EQ(read.tests, table.tests);
  EXPECT_EQ(read.unknown, table.unknown);
  EXPECT_EQ(read.lines, table.lines);
  EXPECT_THAT(read.lines.at("dcfs/a.cc:3").false_side, Optional(IsEmpty()));
}

TEST(ParseReachTest, RefusesWhatIsNoTable) {
  for (std::string_view json :
       {"[", "{}", R"js({"tests": []})js",
        R"js({"tests": [], "unknown": []})js",
        R"js({"tests": [1], "unknown": [], "lines": {}})js"}) {
    EXPECT_FALSE(ParseReach(json).ok()) << json;
  }
}

TEST(ParseReachTest, LeavesOutAnIndexThatIsNoNumber) {
  ASSERT_OK_AND_ASSIGN(ReachTable table,
                       ParseReach(R"js({"tests": ["//t:a"], "unknown": [],
                       "lines": {"dcfs/a.cc:1": {"ran": ["x", 0]}}})js"));
  EXPECT_THAT(table.lines.at("dcfs/a.cc:1").ran, ElementsAre(0));
}

TEST(TestsOfRunTest, ATestWithoutAStatusHasNone) {
  EXPECT_THAT(TestsOfRun(R"js({"id": {"testSummary": {"label": "//t:a"}}})js"),
              ElementsAre(Pair("//t:a", "")));
}

TEST(ParseReachTest, LeavesOutATestThatIsNotInTheList) {
  EXPECT_THAT(ParseReach("[]"), StatusIs(absl::StatusCode::kInvalidArgument));
  ASSERT_OK_AND_ASSIGN(ReachTable table,
                       ParseReach(R"js({"tests": ["//t:a"], "unknown": [],
                           "lines": {"a.cc:1": {"ran": [0, 1]}}})js"));
  EXPECT_THAT(table.lines.at("a.cc:1").ran, ElementsAre(size_t{0}));
}

}  // namespace
}  // namespace dcfs
// NOLINTEND(cppcoreguidelines-avoid-magic-numbers)
