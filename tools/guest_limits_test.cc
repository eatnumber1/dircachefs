// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every row of test/qemu/guest_limits.bzl, measured (GUEST_LIMITS) or not
// (UNMEASURED), names a real test that takes the class the row gives: a
// renamed or deleted test leaves no stale row, and a typo makes no row that
// sizes nothing (russ, 2026-12-19: "Limit class, sizes kept"). The macros
// refuse a test that has no row; this is the other direction. Reads
// //tools:test_graph, whose XML has each test's `timeout`.
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/guest_test_graph.h"
#include "tools/test_environment.h"

namespace {

using ::dcfs::GuestRule;
using ::testing::IsEmpty;

struct Table {
  absl::btree_map<std::string, std::string> measured;  // label -> class
  absl::btree_set<std::string> unmeasured;
};

// The label of a row `    "//pkg:name"...`, or "".
std::string_view LabelOf(std::string_view line) {
  if (!absl::ConsumePrefix(&line, "    \"//")) return "";
  return line.substr(0, line.find('"'));
}

Table ReadTable(std::string_view bzl) {
  Table table;
  bool in_unmeasured = false;
  for (std::string_view line : absl::StrSplit(bzl, '\n')) {
    if (line == "UNMEASURED = [") {
      in_unmeasured = true;
    } else if (line == "]") {
      in_unmeasured = false;
    } else if (std::string_view label = LabelOf(line); !label.empty()) {
      std::string name = absl::StrCat("//", label);
      if (in_unmeasured) {
        table.unmeasured.insert(name);
        continue;
      }
      std::string_view rest = line.substr(line.find("(\"") + 2);
      table.measured[name] = std::string(rest.substr(0, rest.find('"')));
    }
  }
  return table;
}

void Check(const std::string &label, const std::string &list,
           const std::string &expected,
           const absl::btree_map<std::string, GuestRule> &rules,
           std::vector<std::string> *problems) {
  auto rule = rules.find(label);
  if (rule == rules.end()) {
    problems->push_back(absl::StrCat(
        "test/qemu/guest_limits.bzl: ", label, " is in ", list,
        " and is no test; fix: delete the row if the test was renamed or "
        "deleted, or correct the label if it is a typo; see "
        "test/qemu/README.md, \"Guest timeout\""));
  } else if (rule->second.timeout != expected) {
    problems->push_back(absl::StrCat(
        "test/qemu/guest_limits.bzl: ", label, " has the timeout \"",
        rule->second.timeout, "\" and its row in ", list, " says \"", expected,
        "\"; fix: make the test take its class from guest_timeout, or "
        "delete the row; see test/qemu/README.md, \"Guest timeout\""));
  }
}

std::vector<std::string> Problems(
    const Table &table, const absl::btree_map<std::string, GuestRule> &rules) {
  std::vector<std::string> problems;
  for (const auto &[label, name] : table.measured) {
    Check(label, "GUEST_LIMITS", name, rules, &problems);
  }
  for (const std::string &label : table.unmeasured) {
    Check(label, "UNMEASURED", "eternal", rules, &problems);
  }
  return problems;
}

std::string Rule(std::string_view name, std::string_view timeout) {
  return absl::StrCat(R"(<rule class="_host_sh_test" name=")", name, R"(">)",
                      "\n", R"(<string name="timeout" value=")", timeout,
                      R"("/>)", "\n</rule>\n");
}

constexpr std::string_view kBzl =
    "GUEST_LIMITS = {\n"
    "    \"//a:fast_test\": (\"short\", 9, 4.0, 10.0, \"2026-12-19\"),\n"
    "}\n"
    "UNMEASURED = [\n"
    "    \"//a:new_test\",\n"
    "]\n";

TEST(GuestLimitsTest, RowsOfRealTestsWithTheirClassesAreClean) {
  EXPECT_THAT(Problems(ReadTable(kBzl), dcfs::ReadGuestGraph(absl::StrCat(
                                            Rule("//a:fast_test", "short"),
                                            Rule("//a:new_test", "eternal")))),
              IsEmpty());
}

TEST(GuestLimitsTest, ARowOfNoTestIsReportedOfBothLists) {
  std::vector<std::string> problems = Problems(
      ReadTable(kBzl), dcfs::ReadGuestGraph(Rule("//a:other_test", "short")));
  ASSERT_EQ(problems.size(), 2u);
  EXPECT_THAT(problems[0], testing::HasSubstr("//a:fast_test is in "
                                              "GUEST_LIMITS and is no test"));
  EXPECT_THAT(problems[1], testing::HasSubstr("//a:new_test is in UNMEASURED"));
}

TEST(GuestLimitsTest, ARuleReadTwiceKeepsTheFirst) {
  EXPECT_THAT(Problems(ReadTable(kBzl), dcfs::ReadGuestGraph(absl::StrCat(
                                            Rule("//a:fast_test", "short"),
                                            Rule("//a:fast_test", "eternal"),
                                            Rule("//a:new_test", "eternal")))),
              IsEmpty());
}

TEST(GuestLimitsTest, ATestThatTakesAnotherClassIsReported) {
  std::vector<std::string> problems = Problems(
      ReadTable(kBzl),
      dcfs::ReadGuestGraph(absl::StrCat(Rule("//a:fast_test", "eternal"),
                                        Rule("//a:new_test", "short"))));
  ASSERT_EQ(problems.size(), 2u);
  EXPECT_THAT(problems[0], testing::HasSubstr("has the timeout \"eternal\" "
                                              "and its row in GUEST_LIMITS "
                                              "says \"short\""));
  EXPECT_THAT(problems[1], testing::HasSubstr("its row in UNMEASURED says "
                                              "\"eternal\""));
}

TEST(GuestLimitsTest, TheTableOfTheTreeNamesRealTests) {
  absl::StatusOr<std::string> graph =
      dcfs::ReadFileToString(dcfs::RequiredVariable("TEST_GRAPH"));
  absl::StatusOr<std::string> bzl =
      dcfs::ReadFileToString(dcfs::RequiredVariable("GUEST_LIMITS"));
  ASSERT_TRUE(graph.ok()) << graph.status();
  ASSERT_TRUE(bzl.ok()) << bzl.status();
  Table table = ReadTable(*bzl);
  // A table that read as empty would pass.
  EXPECT_GT(table.measured.size(), 300u);
  EXPECT_GT(table.unmeasured.size(), 300u);
  EXPECT_THAT(Problems(table, dcfs::ReadGuestGraph(*graph)), IsEmpty());
}

}  // namespace
