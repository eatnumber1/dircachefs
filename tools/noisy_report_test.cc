// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The report of the noisy job over canned build events: a run with a failed
// test, a flaky one (two of three runs failed) and a timeout lists each, and a
// clean run says so; a damaged event file is an error, not an empty table; the
// logs of the tests that were not clean, and only those, are copied.
#include "tools/noisy_report.h"

#include <sys/types.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::FieldsAre;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::Pair;

// A line of the event file: the summary of a test of which `failed` of `runs`
// runs failed.
std::string Event(std::string_view label, std::string_view status,
                  size_t runs = 1, size_t failed = 0) {
  std::vector<std::string> failures(failed, "{}");
  std::vector<std::string> passes(runs - failed, "{}");
  return absl::StrCat(R"({"id":{"testSummary":{"label":")", label,
                      R"("}},"testSummary":{"overallStatus":")", status,
                      R"(","totalRunCount":)", runs, R"(,"passed":[)",
                      absl::StrJoin(passes, ","), R"(],"failed":[)",
                      absl::StrJoin(failures, ","), "]}}\n");
}

TEST(NoisyReportTest, ACleanRunHasNoFindings) {
  ASSERT_OK_AND_ASSIGN(
      NoisyTestSummaries tests,
      ParseNoisyTestSummaries(absl::StrCat(Event("//a:t", "PASSED", 3),
                                           "{\"id\":{\"started\":{}}}\n\n",
                                           Event("//a:u", "PASSED"))));
  EXPECT_EQ(NoisyReport("plain", tests),
            "### Noisy run: plain\n\n2 tests: 2 passed.\n\n"
            "No failures and no flaky tests.\n");
}

TEST(NoisyReportTest, NoTestsAtAll) {
  EXPECT_THAT(NoisyReport("plain", {}), HasSubstr("\n0 tests: none.\n"));
}

TEST(NoisyReportTest, FailuresFlakesAndTimeoutsAreListed) {
  ASSERT_OK_AND_ASSIGN(
      NoisyTestSummaries tests,
      ParseNoisyTestSummaries(absl::StrCat(Event("//a:slow", "TIMEOUT", 3, 1),
                                           Event("//a:ok", "PASSED", 3),
                                           Event("//a:broken", "FAILED", 3, 3),
                                           Event("//a:racy", "FLAKY", 3, 2))));
  std::string report = NoisyReport("asan", tests);
  EXPECT_THAT(report,
              HasSubstr("4 tests: 1 failed, 1 flaky, 1 passed, 1 timeout.\n"));
  EXPECT_THAT(report, HasSubstr("|---|---|---|\n"
                                "| `//a:broken` | failed | 3 of 3 |\n"
                                "| `//a:racy` | flaky | 2 of 3 |\n"
                                "| `//a:slow` | timeout | 1 of 3 |\n\n"));
  EXPECT_THAT(report, Not(HasSubstr("//a:ok")));
  EXPECT_THAT(report,
              HasSubstr("`noisy-report-*` artifact, under `logs/asan`.\n"));
}

TEST(NoisyReportTest, FieldsThatBazelLeavesOutHaveTheirDefaults) {
  constexpr std::string_view kId =
      R"({"id":{"testSummary":{"label":"//a:t"}},)";
  EXPECT_THAT(
      ParseNoisyTestSummaries(absl::StrCat(kId, R"("testSummary":{}})")),
      IsOkAndHolds(ElementsAre(Pair("//a:t", FieldsAre("NO_STATUS", 1U, 0U)))));
  EXPECT_THAT(
      ParseNoisyTestSummaries(absl::StrCat(
          kId, R"("testSummary":{"passed":[{}],"failed":[{},{}]}})")),
      IsOkAndHolds(ElementsAre(Pair("//a:t", FieldsAre("NO_STATUS", 3U, 2U)))));
}

TEST(NoisyReportTest, ADamagedFileIsAnError) {
  EXPECT_THAT(
      ParseNoisyTestSummaries(
          absl::StrCat(Event("//a:t", "PASSED"), "{not json\n")),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("line 2")));
  EXPECT_THAT(
      ParseNoisyTestSummaries("[]\n"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("line 1")));
  EXPECT_THAT(ParseNoisyTestSummaries("{\"id\":{},\"testSummary\":{}}\n"),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("label")));
}

// The tests of an event file, for the copy of their logs.
NoisyTestSummaries Summaries(const std::string &events) {
  absl::StatusOr<NoisyTestSummaries> tests = ParseNoisyTestSummaries(events);
  EXPECT_THAT(tests, IsOk());
  return tests.ok() ? *tests : NoisyTestSummaries{};
}

TEST(NoisyReportTest, OnlyTheLogsOfFindingsAreCopied) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("report"));
  std::string logs = absl::StrCat(directory, "/testlogs");
  std::string out = absl::StrCat(directory, "/some/out");
  for (std::string_view target : {"good", "racy"}) {
    ASSERT_THAT(ScriptWriteFile(
                    absl::StrCat(logs, "/p/q/", target, "/run_1_of_3/test.log"),
                    target),
                IsOk());
  }
  std::string racy = absl::StrCat(logs, "/p/q/racy");
  ASSERT_THAT(BackingSymlinkat("test.log", DirFd::kCwd,
                               absl::StrCat(racy, "/run_1_of_3/link")),
              IsOk());
  // Links to nothing, to itself, through a file and to a device.
  std::vector<std::pair<std::string_view, std::string_view>> links = {
      {"dangling", "none"},
      {"loop", "loop"},
      {"through", "run_1_of_3/test.log/x"},
      {"device", "/dev/null"}};
  for (const auto &[name, target] : links) {
    ASSERT_THAT(
        BackingSymlinkat(target, DirFd::kCwd, absl::StrCat(racy, "/", name)),
        IsOk());
  }

  constexpr size_t kRuns = 3;
  testing::internal::CaptureStderr();
  absl::Status copied = CopyNoisyLogs(
      Summaries(absl::StrCat(Event("//p/q:good", "PASSED"),
                             Event("//p/q:gone", "FAILED"),
                             Event("//p/q:racy", "FLAKY", kRuns, 1))),
      logs, out);
  std::string said = testing::internal::GetCapturedStderr();
  EXPECT_THAT(copied, IsOk());
  EXPECT_THAT(said, HasSubstr("left out "));
  // Those links and the clean test's directory are not there.
  EXPECT_THAT(ListTree(out),
              IsOkAndHolds(ElementsAre(
                  absl::StrCat(out, "/p"), absl::StrCat(out, "/p/q"),
                  absl::StrCat(out, "/p/q/racy"),
                  absl::StrCat(out, "/p/q/racy/run_1_of_3"),
                  absl::StrCat(out, "/p/q/racy/run_1_of_3/link"),
                  absl::StrCat(out, "/p/q/racy/run_1_of_3/test.log"))));
  EXPECT_THAT(
      ScriptReadFile(absl::StrCat(out, "/p/q/racy/run_1_of_3/test.log")),
      IsOkAndHolds("racy"));
  EXPECT_THAT(ScriptReadFile(absl::StrCat(out, "/p/q/racy/run_1_of_3/link")),
              IsOkAndHolds("racy"));
}

TEST(NoisyReportTest, ALogThatCannotBeReadIsAnError) {
  if (syscalls::geteuid() == 0) GTEST_SKIP() << "root reads whatever the mode";
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("unread"));
  NoisyTestSummaries tests = Summaries(
      absl::StrCat(Event("//p:file", "FAILED"), Event("//p:t", "FAILED")));
  std::string logs = absl::StrCat(directory, "/logs");
  std::string out = absl::StrCat(directory, "/out");
  // A file where a test's log directory would be is skipped.
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(logs, "/p/file"), "x"), IsOk());
  std::string log = absl::StrCat(logs, "/p/t/test.log");
  ASSERT_THAT(ScriptWriteFile(log, "x"), IsOk());
  EXPECT_THAT(CopyNoisyLogs(tests, logs, out), IsOk());

  constexpr mode_t kNoAccess = 0;
  constexpr mode_t kUsualFile = 0644;
  ASSERT_THAT(syscalls::chmod(log, kNoAccess), IsOk());
  EXPECT_THAT(CopyNoisyLogs(tests, logs, out),
              StatusIs(absl::StatusCode::kPermissionDenied));
  ASSERT_THAT(syscalls::chmod(log, kUsualFile), IsOk());

  std::string below = absl::StrCat(logs, "/p/t/below");
  ASSERT_THAT(MakeDirectory(below), IsOk());
  ASSERT_THAT(syscalls::chmod(below, kNoAccess), IsOk());
  EXPECT_THAT(CopyNoisyLogs(tests, logs, out),
              StatusIs(absl::StatusCode::kPermissionDenied));
}

TEST(NoisyReportTest, ADirectoryForTheLogsBelowAFileIsAnError) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("full"));
  std::string file = absl::StrCat(directory, "/file");
  ASSERT_THAT(ScriptWriteFile(file, "x"), IsOk());
  EXPECT_THAT(CopyNoisyLogs({}, directory, absl::StrCat(file, "/out")),
              Not(IsOk()));
}

}  // namespace
}  // namespace dcfs
