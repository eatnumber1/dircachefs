// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_noisy.h"

#include <algorithm>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "tools/ci_test_driver.h"
#include "tools/noisy_report.h"
#include "tools/noisy_verdicts.h"
#include "tools/text_files.h"

namespace dcfs {
namespace {

// Bazel's exit status when the build was good and a test failed
// (https://bazel.build/run/scripts, "What exit code will I get?").
constexpr int kTestsFailed = 3;

constexpr int kVerdictsDiffer = 1;
constexpr int kNoReport = 2;

// Where an invocation called `name` writes its profile: beside `profile`,
// since the job makes several.
std::string ProfileOf(std::string_view profile, std::string_view name) {
  if (profile.empty()) return "";
  absl::ConsumeSuffix(&profile, ".json.gz");
  return absl::StrCat(profile, "-", name, ".json.gz");
}

absl::Status Report(std::string_view name, std::string_view events,
                    std::string_view testlogs, std::string_view logs,
                    const CiEnvironment &environment, CiHost &host) {
  ASSIGN_OR_RETURN(NoisyTestSummaries tests, ParseNoisyTestSummaries(events));
  std::string report = NoisyReport(name, tests);
  if (environment.summary.empty()) {
    host.Out(report);
  } else {
    RETURN_IF_ERROR(
        host.WriteFile(environment.summary, report, OldText::kKept));
  }
  return CopyNoisyLogs(tests, testlogs, logs);
}

// Whether the runs of each test have the same verdicts. The same tests, the
// same inputs, other verdicts: the test relies on a timer or races, and its
// cache key does not say what it will do. Split it into a test per
// interleaving (test/qemu/README.md, "A noisy run").
bool VerdictsAgree(std::string_view testlogs, CiHost &host) {
  absl::StatusOr<std::vector<std::string>> problems =
      CompareNoisyVerdicts(testlogs);
  if (!problems.ok()) {
    host.Err(absl::StrCat("noisy: ", problems.status(), "\n"));
    return false;
  }
  for (const std::string &problem : *problems) {
    host.Err(absl::StrCat(problem, "\n"));
  }
  if (problems->empty()) return true;
  host.Err(absl::StrCat("noisy: ", problems->size(),
                        " target(s) printed different verdicts in runs that "
                        "had the same inputs\n"));
  return false;
}

}  // namespace

int DriveCiNoisy(std::string_view name, std::span<const std::string> args,
                 std::string_view workspace, CiEnvironment environment,
                 CiHost &host) {
  std::string directory = absl::StrCat(workspace, "/noisy-report");
  if (absl::Status made = host.MakeDirectories(directory); !made.ok()) {
    host.Err(absl::StrCat("noisy: ", made, "\n"));
    return kNoReport;
  }
  std::string event_file = absl::StrCat(directory, "/", name, ".bep.json");
  // The tests that are quiet by definition are left out. A noisy guest has two
  // virtual CPUs and a runner has four, so two guests run at a time.
  std::vector<std::string> driven = {
      "--test_env=DCFS_NOISY=1", "--test_tag_filters=-quiet-only",
      "--local_test_jobs=2", "--runs_per_test_detects_flakes",
      absl::StrCat("--build_event_json_file=", event_file)};
  driven.insert(driven.end(), args.begin(), args.end());
  environment.profile = ProfileOf(environment.profile, name);
  int status = DriveCiTest(driven, environment, host);

  std::string testlogs = absl::StrCat(workspace, "/bazel-testlogs");
  bool differ = false;
  absl::StatusOr<std::string> events = host.ReadFile(event_file);
  // Nothing was tested (a shard with nothing in it): no file, no report.
  if (!absl::IsNotFound(events.status())) {
    absl::Status reported = events.status();
    if (reported.ok()) {
      reported =
          Report(name, *events, testlogs,
                 absl::StrCat(directory, "/logs/", name), environment, host);
    }
    if (!reported.ok()) {
      host.Err(absl::StrCat("noisy: ", reported, "\n"));
      status = kNoReport;
    }
    // Only an invocation that ran its tests more than once has runs to
    // compare. It reads every run under bazel-testlogs, not only this
    // invocation's: CI starts from a fresh output base, but a local run in a
    // reused checkout also compares the runs an earlier one left.
    differ =
        std::ranges::any_of(args,
                            [](std::string_view arg) {
                              return absl::StartsWith(arg, "--runs_per_test=");
                            }) &&
        !VerdictsAgree(testlogs, host);
  }
  if (status != 0 && status != kTestsFailed) return status;
  return differ ? kVerdictsDiffer : 0;
}

}  // namespace dcfs
