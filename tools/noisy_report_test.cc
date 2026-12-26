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

TEST(NoisyReportTest, TheProgramReportsAndCopiesOnlyTheLogsOfFindings) {
  std::string program = ScriptPathFromEnv("NOISY_REPORT");
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("report"));
  std::string bep = absl::StrCat(directory, "/bep.json");
  std::string logs = absl::StrCat(directory, "/testlogs");
  std::string out = absl::StrCat(directory, "/some/out");
  ASSERT_THAT(
      ScriptWriteFile(bep, absl::StrCat(Event("//p/q:good", "PASSED"),
                                        Event("//p/q:gone", "FAILED"),
                                        Event("//p/q:racy", "FLAKY", 3, 1))),
      IsOk());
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

  ASSERT_OK_AND_ASSIGN(
      ScriptOutcome outcome,
      RunScript(program, {"--name=x", absl::StrCat("--bep=", bep),
                          absl::StrCat("--testlogs=", logs),
                          absl::StrCat("--logs_out=", out)}));
  EXPECT_EQ(outcome.exit_code, 0) << outcome.output;
  EXPECT_THAT(outcome.output, HasSubstr("| `//p/q:racy` | flaky | 1 of 3 |"));
  EXPECT_THAT(outcome.output, HasSubstr("left out "));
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

TEST(NoisyReportTest, TheProgramFailsOnAFileItCannotRead) {
  std::string program = ScriptPathFromEnv("NOISY_REPORT");
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("damaged"));
  std::string bep = absl::StrCat("--bep=", directory, "/bep.json");
  std::string logs = absl::StrCat("--testlogs=", directory);
  std::string out = absl::StrCat("--logs_out=", directory, "/out");
  ASSERT_OK_AND_ASSIGN(ScriptOutcome missing,
                       RunScript(program, {"--name=x", bep, logs, out}));
  EXPECT_EQ(missing.exit_code, 2);
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(directory, "/bep.json"), "{not\n"),
              IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome damaged,
                       RunScript(program, {"--name=x", bep, logs, out}));
  EXPECT_EQ(damaged.exit_code, 2);
  // Each flag left out in turn.
  std::vector<std::string> all = {"--name=x", bep, logs, out};
  for (size_t i = 0; i < all.size(); ++i) {
    std::vector<std::string> args = all;
    args.erase(args.begin() + static_cast<ptrdiff_t>(i));
    ASSERT_OK_AND_ASSIGN(ScriptOutcome short_of_one, RunScript(program, args));
    EXPECT_EQ(short_of_one.exit_code, 2);
    EXPECT_THAT(short_of_one.output, HasSubstr("usage: "));
  }
  ASSERT_OK_AND_ASSIGN(ScriptOutcome unknown, RunScript(program, {"--no"}));
  EXPECT_EQ(unknown.exit_code, 2);
}

TEST(NoisyReportTest, TheProgramFailsOnALogItCannotRead) {
  if (syscalls::geteuid() == 0) GTEST_SKIP() << "root reads whatever the mode";
  std::string program = ScriptPathFromEnv("NOISY_REPORT");
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("unread"));
  std::string bep = absl::StrCat(directory, "/bep.json");
  ASSERT_THAT(ScriptWriteFile(bep, absl::StrCat(Event("//p:file", "FAILED"),
                                                Event("//p:t", "FAILED"))),
              IsOk());
  std::vector<std::string> args = {
      "--name=x", absl::StrCat("--bep=", bep),
      absl::StrCat("--testlogs=", directory, "/logs"),
      absl::StrCat("--logs_out=", directory, "/out")};
  // A file where a test's log directory would be is skipped.
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(directory, "/logs/p/file"), "x"),
              IsOk());
  std::string log = absl::StrCat(directory, "/logs/p/t/test.log");
  ASSERT_THAT(ScriptWriteFile(log, "x"), IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome readable, RunScript(program, args));
  EXPECT_EQ(readable.exit_code, 0);

  constexpr mode_t kNoAccess = 0;
  constexpr mode_t kUsualFile = 0644;
  ASSERT_THAT(syscalls::chmod(log, kNoAccess), IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome file, RunScript(program, args));
  EXPECT_EQ(file.exit_code, 2);
  EXPECT_THAT(file.output, HasSubstr("PERMISSION_DENIED"));
  ASSERT_THAT(syscalls::chmod(log, kUsualFile), IsOk());

  std::string below = absl::StrCat(directory, "/logs/p/t/below");
  ASSERT_THAT(MakeDirectory(below), IsOk());
  ASSERT_THAT(syscalls::chmod(below, kNoAccess), IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome tree, RunScript(program, args));
  EXPECT_EQ(tree.exit_code, 2);
  EXPECT_THAT(tree.output, HasSubstr("PERMISSION_DENIED"));
}

TEST(NoisyReportTest, TheProgramFailsOnAWriteThatFails) {
  std::string program = ScriptPathFromEnv("NOISY_REPORT");
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("full"));
  std::string bep = absl::StrCat(directory, "/bep.json");
  ASSERT_THAT(ScriptWriteFile(bep, Event("//p:t", "FAILED")), IsOk());
  std::vector<std::string> args = {"-c",
                                   R"(exec "$0" "$@" >/dev/full)",
                                   program,
                                   "--name=x",
                                   absl::StrCat("--bep=", bep),
                                   absl::StrCat("--testlogs=", directory),
                                   absl::StrCat("--logs_out=", directory)};
  ASSERT_OK_AND_ASSIGN(ScriptOutcome report, RunScript("/bin/sh", args));
  EXPECT_EQ(report.exit_code, 2);
  EXPECT_THAT(report.output, HasSubstr("writing the report failed"));

  // The logs' directory would be below a file.
  args[1] = R"(exec "$0" "$@")";
  args.back() = absl::StrCat("--logs_out=", bep, "/out");
  ASSERT_OK_AND_ASSIGN(ScriptOutcome logs, RunScript("/bin/sh", args));
  EXPECT_EQ(logs.exit_code, 2);
}

}  // namespace
}  // namespace dcfs
