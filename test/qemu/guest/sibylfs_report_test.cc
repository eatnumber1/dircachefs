// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The SibylFS run's report (guest/sibylfs_report.h) over made-up verdicts: the
// cases guest/sibylfs.sh's shell had no test for, and those that
// test/qemu/sibylfs_lib_test.cc held for the checks that moved here.
#include "test/qemu/guest/sibylfs_report.h"

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::testonly {
namespace {
using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::IsSupersetOf;
using ::testing::Not;
using ::testing::StartsWith;

constexpr char kExpectedPath[] = "/sibylfs/sibylfs.ext4.expected_divergences";

// Sizes of runs: a short one, one the suite-sane check accepts, and the half
// of it that is the least the model must allow.
constexpr int kShortRun = 4;
constexpr int kSaneRun = 20;
constexpr int kHalfOfRun = 10;

// `count` scripts "<prefix>0" ... that both the model on dcfs and on the
// backing file system `dcfs` and `backing` say.
std::vector<SibylfsVerdict> Many(const std::string &prefix, int count, int dcfs,
                                 int backing) {
  std::vector<SibylfsVerdict> verdicts;
  verdicts.reserve(static_cast<size_t>(count));
  for (int i = 0; i < count; ++i) {
    verdicts.push_back(
        {.script = absl::StrCat(prefix, i), .dcfs = dcfs, .backing = backing});
  }
  return verdicts;
}

std::vector<SibylfsVerdict> Plus(std::vector<SibylfsVerdict> verdicts,
                                 SibylfsVerdict more) {
  verdicts.push_back(std::move(more));
  return verdicts;
}

SibylfsReport Native(const std::vector<SibylfsVerdict> &verdicts,
                     const std::vector<std::string> &listed) {
  return MakeSibylfsReport(SibylfsMode::kNative, "ext4", verdicts, listed, {});
}

SibylfsReport Dcfs(const std::vector<SibylfsVerdict> &verdicts,
                   const std::vector<std::string> &expected = {}) {
  return MakeSibylfsReport(SibylfsMode::kDcfs, "ext4", verdicts, {}, expected);
}

// Native: a run whose scripts a..c are accepted and d, e rejected by the model
// (the backing column is the dcfs one: the run has no dcfs).
std::vector<SibylfsVerdict> NativeRun() {
  return {{.script = "a", .dcfs = 0, .backing = 0},
          {.script = "b", .dcfs = 0, .backing = 0},
          {.script = "c", .dcfs = 0, .backing = 0},
          {.script = "d", .dcfs = 1, .backing = 1},
          {.script = "e", .dcfs = 1, .backing = 1}};
}

TEST(SibylfsReportNativeTest, RejectionsEqualToTheListedPass) {
  SibylfsReport report = Native(NativeRun(), {"d", "e"});
  EXPECT_THAT(report.lines, ElementsAre("TEST sibylfs-suite-sane PASS",
                                        "TEST sibylfs-backing-as-listed PASS"));
  EXPECT_FALSE(report.failed);
}

TEST(SibylfsReportNativeTest, TheOrderOfTheListIsNotTheOrderOfTheRun) {
  EXPECT_FALSE(Native(NativeRun(), {"e", "d"}).failed);
}

TEST(SibylfsReportNativeTest, AListedScriptTheModelNowAcceptsFails) {
  SibylfsReport report = Native(NativeRun(), {"c", "d", "e"});
  EXPECT_THAT(report.lines,
              ElementsAre("TEST sibylfs-suite-sane PASS", "backing-rejected: d",
                          "backing-rejected: e",
                          "TEST sibylfs-backing-as-listed FAIL (not the "
                          "listed rejections)"));
  EXPECT_TRUE(report.failed);
  EXPECT_FALSE(report.suite_insane);
}

TEST(SibylfsReportNativeTest, ARejectionThatIsNotListedFails) {
  SibylfsReport report = Native(NativeRun(), {"d"});
  EXPECT_THAT(report.lines,
              ElementsAre("TEST sibylfs-suite-sane PASS", "backing-rejected: d",
                          "backing-rejected: e",
                          "TEST sibylfs-backing-as-listed FAIL (not the "
                          "listed rejections)"));
  EXPECT_TRUE(report.failed);
}

TEST(SibylfsReportNativeTest, AnEmptyListAndNoRejectionsPass) {
  SibylfsReport report = Native(Many("a", kShortRun, 0, 0), {});
  EXPECT_THAT(report.lines, ElementsAre("TEST sibylfs-suite-sane PASS",
                                        "TEST sibylfs-backing-as-listed PASS"));
}

TEST(SibylfsReportNativeTest, AnEmptyListAndARejectionFail) {
  SibylfsReport report = Native(Plus(Many("a", kShortRun, 0, 0),
                                     {.script = "z", .dcfs = 1, .backing = 1}),
                                {});
  EXPECT_THAT(report.lines, Contains("backing-rejected: z"));
  EXPECT_TRUE(report.failed);
}

TEST(SibylfsReportNativeTest, AListedScriptThatDidNotRunSaysNothing) {
  SibylfsReport report = Native(NativeRun(), {"d", "e", "other-shard"});
  EXPECT_THAT(report.lines, ElementsAre("TEST sibylfs-suite-sane PASS",
                                        "TEST sibylfs-backing-as-listed PASS"));
}

TEST(SibylfsReportNativeTest, ARunThatIsNotSaneEndsBeforeTheComparison) {
  // Three of five accepted is sane; one of five is not, and the listed
  // rejections being exactly the run's would otherwise pass.
  std::vector<SibylfsVerdict> run = {{.script = "a", .dcfs = 0, .backing = 0},
                                     {.script = "b", .dcfs = 1, .backing = 1},
                                     {.script = "c", .dcfs = 1, .backing = 1},
                                     {.script = "d", .dcfs = 1, .backing = 1},
                                     {.script = "e", .dcfs = 1, .backing = 1}};
  SibylfsReport report = Native(run, {"b", "c", "d", "e"});
  ASSERT_EQ(report.lines.size(), 1);
  EXPECT_THAT(report.lines[0],
              StartsWith("TEST sibylfs-suite-sane FAIL (the model "
                         "allowed 1 of 5 traces of ext4 directly (0 "
                         "without a verdict)"));
  EXPECT_TRUE(report.failed);
  EXPECT_TRUE(report.suite_insane);
}

TEST(SibylfsReportDcfsTest, NoRegressionPasses) {
  SibylfsReport report = Dcfs({{.script = "a", .dcfs = 0, .backing = 0},
                               {.script = "b", .dcfs = 1, .backing = 1},
                               {.script = "c", .dcfs = 0, .backing = 1},
                               {.script = "d", .dcfs = 0, .backing = 0}});
  EXPECT_THAT(report.lines,
              ElementsAre("sibylfs.sh: SUMMARY fstype=ext4 scripts=4 "
                          "dcfs_accepted=3 backing_accepted=2 "
                          "both_rejected=1 accepted_only_through_dcfs=1 "
                          "rejected_only_through_dcfs=0",
                          "TEST sibylfs-suite-sane PASS",
                          "TEST sibylfs-no-regressions PASS"));
  EXPECT_FALSE(report.failed);
}

TEST(SibylfsReportDcfsTest, ARegressionThatIsNotExpectedFails) {
  SibylfsReport report = Dcfs({{.script = "a", .dcfs = 0, .backing = 0},
                               {.script = "b", .dcfs = 1, .backing = 0},
                               {.script = "c", .dcfs = 0, .backing = 0}});
  EXPECT_THAT(
      report.lines,
      ElementsAre(
          "sibylfs.sh: SUMMARY fstype=ext4 scripts=3 dcfs_accepted=2 "
          "backing_accepted=3 both_rejected=0 accepted_only_through_dcfs=0 "
          "rejected_only_through_dcfs=1",
          "TEST sibylfs-suite-sane PASS",
          absl::StrCat("sibylfs.sh: rejected through dcfs, accepted on ext4, "
                       "and not in ",
                       kExpectedPath, ":"),
          "dcfs-rejected: b",
          "TEST sibylfs-no-regressions FAIL (1 script(s), see above)"));
  EXPECT_TRUE(report.failed);
  EXPECT_FALSE(report.suite_insane);
}

TEST(SibylfsReportDcfsTest, NoVerdictThroughDcfsIsRejectedThroughDcfs) {
  // Verdict 2 on the dcfs side is a regression like 1, and the run is not
  // sane either, so both checks fail.
  SibylfsReport report = Dcfs({{.script = "a", .dcfs = 0, .backing = 0},
                               {.script = "b", .dcfs = 2, .backing = 0},
                               {.script = "c", .dcfs = 0, .backing = 0}});
  EXPECT_THAT(report.lines, Contains("dcfs-rejected: b"));
  EXPECT_THAT(report.lines,
              Contains(StartsWith("TEST sibylfs-suite-sane FAIL (the model "
                                  "allowed 3 of 3 traces of ext4 directly (1 "
                                  "without a verdict)")));
  EXPECT_TRUE(report.suite_insane);
}

TEST(SibylfsReportDcfsTest, AnExpectedRegressionPasses) {
  SibylfsReport report = Dcfs({{.script = "a", .dcfs = 0, .backing = 0},
                               {.script = "b", .dcfs = 1, .backing = 0},
                               {.script = "c", .dcfs = 0, .backing = 0}},
                              {"b"});
  EXPECT_THAT(report.lines, Contains("TEST sibylfs-no-regressions PASS"));
  EXPECT_THAT(report.lines, Not(Contains(StartsWith("info:"))));
  EXPECT_FALSE(report.failed);
}

TEST(SibylfsReportDcfsTest, AnExpectedScriptNowAcceptedIsReported) {
  SibylfsReport report = Dcfs({{.script = "a", .dcfs = 0, .backing = 0},
                               {.script = "b", .dcfs = 0, .backing = 0},
                               {.script = "c", .dcfs = 0, .backing = 0}},
                              {"b"});
  EXPECT_THAT(report.lines,
              Contains(absl::StrCat("info: b is no longer rejected through "
                                    "dcfs; consider removing it from ",
                                    kExpectedPath)));
  EXPECT_THAT(report.lines, Contains("TEST sibylfs-no-regressions PASS"));
  EXPECT_FALSE(report.failed);
}

TEST(SibylfsReportDcfsTest, AnExpectedScriptOfAnotherShardSaysNothing) {
  SibylfsReport report = Dcfs({{.script = "a", .dcfs = 0, .backing = 0},
                               {.script = "b", .dcfs = 0, .backing = 0}},
                              {"other-shard"});
  EXPECT_THAT(report.lines, Not(Contains(StartsWith("info:"))));
  EXPECT_THAT(report.lines, Not(Contains(HasSubstr("other-shard"))));
}

TEST(SibylfsReportDcfsTest, AScriptRejectedOnBothIsNotAProblem) {
  SibylfsReport report = Dcfs({{.script = "a", .dcfs = 0, .backing = 0},
                               {.script = "b", .dcfs = 0, .backing = 0},
                               {.script = "c", .dcfs = 1, .backing = 1}},
                              {"c"});
  EXPECT_THAT(report.lines, Contains("TEST sibylfs-no-regressions PASS"));
  EXPECT_THAT(report.lines, Contains(StartsWith("info: c ")));
}

TEST(SibylfsReportDcfsTest, ARunInDcfsModeThatIsNotSaneStillCompares) {
  SibylfsReport report = Dcfs({{.script = "a", .dcfs = 1, .backing = 1},
                               {.script = "b", .dcfs = 1, .backing = 1},
                               {.script = "c", .dcfs = 1, .backing = 0}});
  EXPECT_TRUE(report.suite_insane);
  EXPECT_THAT(report.lines, Contains("dcfs-rejected: c"));
}

TEST(SibylfsSuiteSaneTest, ARunWithNoScriptFails) {
  SibylfsReport report = Dcfs({});
  EXPECT_TRUE(report.suite_insane);
  EXPECT_THAT(report.lines,
              Contains(StartsWith("TEST sibylfs-suite-sane FAIL (the "
                                  "model allowed 0 of 0 traces")));
}

TEST(SibylfsSuiteSaneTest, ATraceWithoutAVerdictOnTheBackingFails) {
  SibylfsReport report = Dcfs(Plus(Many("s", kSaneRun, 0, 0),
                                   {.script = "t", .dcfs = 0, .backing = 2}));
  EXPECT_TRUE(report.suite_insane);
  EXPECT_THAT(report.lines,
              Contains(StartsWith("TEST sibylfs-suite-sane FAIL "
                                  "(the model allowed 20 of 21")));
  EXPECT_THAT(report.lines, Contains(HasSubstr("(1 without a verdict)")));
}

TEST(SibylfsSuiteSaneTest, ATraceWithoutAVerdictThroughDcfsFails) {
  SibylfsReport report = Dcfs(Plus(Many("s", kSaneRun, 0, 0),
                                   {.script = "t", .dcfs = 2, .backing = 0}));
  EXPECT_TRUE(report.suite_insane);
  EXPECT_THAT(report.lines,
              Contains(StartsWith("TEST sibylfs-suite-sane FAIL "
                                  "(the model allowed 21 of 21")));
  EXPECT_THAT(report.lines, Contains(HasSubstr("(1 without a verdict)")));
}

TEST(SibylfsSuiteSaneTest, ExactlyHalfAllowedPasses) {
  std::vector<SibylfsVerdict> run = Many("s", kHalfOfRun, 1, 1);
  for (const SibylfsVerdict &verdict : Many("t", kHalfOfRun, 0, 0)) {
    run.push_back(verdict);
  }
  SibylfsReport report = Dcfs(run);
  EXPECT_FALSE(report.suite_insane);
  EXPECT_THAT(report.lines, Contains("TEST sibylfs-suite-sane PASS"));
}

TEST(SibylfsSuiteSaneTest, UnderHalfAllowedFails) {
  std::vector<SibylfsVerdict> run = Many("s", kHalfOfRun + 1, 1, 1);
  for (const SibylfsVerdict &verdict : Many("t", kHalfOfRun - 1, 0, 0)) {
    run.push_back(verdict);
  }
  SibylfsReport report = Dcfs(run);
  EXPECT_TRUE(report.suite_insane);
  EXPECT_THAT(report.lines, Contains(StartsWith("TEST sibylfs-suite-sane FAIL "
                                                "(the model allowed 9 of 20")));
}

TEST(SibylfsReportDcfsTest, TwoRegressionsAreListedInSortedOrder) {
  SibylfsReport report = Dcfs({{.script = "a", .dcfs = 0, .backing = 0},
                               {.script = "z", .dcfs = 1, .backing = 0},
                               {.script = "c", .dcfs = 0, .backing = 0},
                               {.script = "m", .dcfs = 1, .backing = 0},
                               {.script = "b", .dcfs = 0, .backing = 0}});
  EXPECT_TRUE(report.failed);
  EXPECT_THAT(report.lines,
              IsSupersetOf({"dcfs-rejected: m", "dcfs-rejected: z"}));
  auto m = absl::c_find(report.lines, "dcfs-rejected: m");
  EXPECT_EQ(m + 1, absl::c_find(report.lines, "dcfs-rejected: z"));
  EXPECT_THAT(report.lines,
              Contains("TEST sibylfs-no-regressions FAIL (2 script(s), see "
                       "above)"));
}

TEST(SibylfsListsTest, ListedScriptsAreTheLinesThatStartWithALowerCaseLetter) {
  EXPECT_THAT(ListedScripts("# a comment\n\nopen/a-int.trace\n  indented\n"
                            "Upper\nstat/b-int.trace\n"),
              ElementsAre("open/a-int.trace", "stat/b-int.trace"));
  EXPECT_THAT(ListedScripts(""), IsEmpty());
  EXPECT_THAT(ListedScripts("# only a comment\n"), IsEmpty());
}

TEST(SibylfsListsTest,
     ExpectedScriptsAreSortedOnceEachWithoutCommentsAndBlanks) {
  EXPECT_THAT(ExpectedScripts("# why\nb\n\na\n# more\nb\n"),
              ElementsAre("a", "b"));
  EXPECT_THAT(ExpectedScripts(""), IsEmpty());
}

TEST(SibylfsVerdictsTest, TheLoopsLinesParse) {
  absl::StatusOr<std::vector<SibylfsVerdict>> verdicts =
      ParseVerdicts("a/b 0 1\nc 2 0\n");
  ASSERT_THAT(verdicts, IsOk());
  ASSERT_EQ(verdicts->size(), 2);
  EXPECT_EQ((*verdicts)[0].script, "a/b");
  EXPECT_EQ((*verdicts)[0].dcfs, 0);
  EXPECT_EQ((*verdicts)[0].backing, 1);
  EXPECT_EQ((*verdicts)[1].dcfs, 2);
}

TEST(SibylfsVerdictsTest, ALineThatIsNotThreeFieldsIsRefused) {
  EXPECT_THAT(ParseVerdicts("a 0\n"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ParseVerdicts("a x 0\n"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

// Twenty scripts both the model on dcfs and on the backing accepts.
std::string Clean() {
  std::string text;
  for (int i = 0; i < kSaneRun; ++i) {
    absl::StrAppend(&text, "s", i, " 0 0\n");
  }
  return text;
}

// The exit statuses guest/sibylfs.sh reads.
TEST(SibylfsExitStatusTest, AFailedCheckMapsTo1) {
  // b is rejected through dcfs and accepted on the backing: a regression.
  EXPECT_EQ(SibylfsExitStatus(ReportFromTexts("dcfs", "ext4",
                                              "a 0 0\nb 1 0\nc 0 0\n", "", "")),
            1);
}

TEST(SibylfsExitStatusTest, AnInsaneRunMapsTo2) {
  EXPECT_EQ(SibylfsExitStatus(
                ReportFromTexts("dcfs", "ext4", "a 1 1\nb 1 1\n", "", "")),
            2);
}

TEST(SibylfsExitStatusTest, APassedRunMapsTo0) {
  EXPECT_EQ(SibylfsExitStatus(ReportFromTexts("dcfs", "ext4", Clean(), "", "")),
            0);
}

TEST(SibylfsExitStatusTest, AnUnreadableOrMalformedInputMapsTo3) {
  EXPECT_EQ(
      SibylfsExitStatus(ReportFromTexts("sideways", "ext4", Clean(), "", "")),
      3);
  EXPECT_EQ(SibylfsExitStatus(
                ReportFromTexts("dcfs", "ext4", "not a verdict\n", "", "")),
            3);
}

}  // namespace
}  // namespace dcfs::testonly
