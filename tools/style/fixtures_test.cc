// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/style/fixtures.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/style/tidy_output.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

struct Report {
  int line = 1;
  std::string rule;
};

// The problems of the fixture `name` with `text` when the tools report
// `reports` of it.
std::vector<std::string> Problems(std::string_view name, std::string_view text,
                                  const std::vector<Report> &reports) {
  std::string path = absl::StrCat("tools/style_matchers/", name);
  std::vector<StyleFinding> findings;
  findings.reserve(reports.size());
  for (const Report &report : reports) {
    findings.push_back({.file = path,
                        .line = report.line,
                        .column = 1,
                        .rule = report.rule,
                        .message = ""});
  }
  return FixtureProblems(findings, {{path, std::string(text)}});
}

constexpr std::string_view kMarked = "int f() {\n  return 1;  // HIT\n}\n";

TEST(FixtureProblemsTest, ABadFileHasExactlyItsMarkedReports) {
  for (std::string_view name :
       {"banned_std_bad.cc", "banned_std_paths/dcfs/y.cc"}) {
    EXPECT_THAT(Problems(name, kMarked,
                         {{.line = 2, .rule = "banned_std"},
                          {.line = 1, .rule = "misc-a"}}),
                IsEmpty());
    EXPECT_THAT(Problems(name, kMarked, {}),
                ElementsAre(HasSubstr(":2: banned_std does not report")));
    EXPECT_THAT(Problems(name, kMarked,
                         {{.line = 2, .rule = "banned_std"},
                          {.line = 1, .rule = "banned_std"}}),
                ElementsAre(HasSubstr(":1: banned_std reports a line that is "
                                      "not marked")));
  }
}

TEST(FixtureProblemsTest, AGoodFileHasNoReportOfItsRule) {
  for (std::string_view name :
       {"banned_std_good.cc", "banned_std_exempt_test.cc",
        "testonly/banned_std_exempt.cc"}) {
    EXPECT_THAT(Problems(name, "int x;\n", {{.line = 1, .rule = "misc-a"}}),
                IsEmpty());
    EXPECT_THAT(Problems(name, "int x;\n", {{.line = 1, .rule = "banned_std"}}),
                ElementsAre(HasSubstr("reports in a file it must not")));
  }
}

TEST(FixtureProblemsTest, TheBadTidyFileHasAtLeastItsMarkedReports) {
  constexpr std::string_view kText = "int f() {  // HIT misc-a\n}\n";
  EXPECT_THAT(
      Problems("tidy_bad.cc", kText,
               {{.line = 1, .rule = "misc-a"}, {.line = 2, .rule = "misc-b"}}),
      IsEmpty());
  EXPECT_THAT(Problems("tidy_bad.cc", kText, {}),
              ElementsAre(HasSubstr("the fixture marks misc-a")));
}

TEST(FixtureProblemsTest, TheGoodTidyFileHasNoReportAtAll) {
  EXPECT_THAT(Problems("tidy_good.cc", "int x;\n", {}), IsEmpty());
  EXPECT_THAT(
      Problems("tidy_good.cc", "int x;\n", {{.line = 1, .rule = "misc-b"}}),
      ElementsAre(HasSubstr("must have no finding")));
}

TEST(FixtureProblemsTest, AFileOfNoMatcherIsRefused) {
  EXPECT_THAT(Problems("nothing_bad.cc", "int x;\n", {}),
              ElementsAre(HasSubstr("no matcher named nothing")));
}

}  // namespace
}  // namespace dcfs
