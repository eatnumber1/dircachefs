// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/killers.h"

#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/program_host.h"
#include "tools/mutation/test_graph.h"
#include "tools/mutation/verdict.h"

namespace dcfs {
namespace {

// A size filter chooses what runs, not what is built, and a model is checked by
// a build action (third_party/tlaplus/tlc.bzl): without this each mutant of a
// model checks the large ones too.
constexpr std::string_view kSelectedAlone = "--build_tests_only";
constexpr std::string_view kFast = "--config=fast";
// A trace test records its guest in a build action. A guest that fails on the
// mutant then reads as a build that failed, which names no test that noticed.
constexpr std::string_view kGuestInTest = "--//formal:trace_guest_in_test";
constexpr std::string_view kSmallAndMedium = "--test_size_filters=small,medium";

constexpr std::string_view kDaemonQuery =
    R"(attr(srcs, "dcfs:main.cc", kind(cc_binary, //dcfs/...)))";
constexpr std::string_view kSmallTestsQuery =
    "attr(size, small, tests(//dcfs/...)) + ";

std::string SetOf(std::span<const std::string> labels) {
  return absl::StrCat("set(", absl::StrJoin(labels, " "), ")");
}

}  // namespace

std::vector<KillerPhase> ParsePhases(std::string_view text) {
  std::vector<KillerPhase> phases;
  for (std::string_view phase :
       absl::StrSplit(text, ';', absl::SkipWhitespace())) {
    phases.push_back(absl::StrSplit(phase, ' ', absl::SkipEmpty()));
  }
  return phases;
}

std::vector<KillerPhase> DefaultPhases(MutantLanguage language,
                                       bool small_only) {
  if (language == MutantLanguage::kCpp) {
    return {{std::string(kSelectedAlone), std::string(kFast), "//dcfs/..."},
            {std::string(kTraceTest)}};
  }
  std::vector<KillerPhase> phases = {
      {std::string(kSelectedAlone), std::string(kFast), "//formal/..."}};
  if (!small_only) {
    phases.push_back({std::string(kSelectedAlone), std::string(kSmallAndMedium),
                      "//formal/..."});
  }
  return phases;
}

KillerPhase SmallTestsPhase(std::span<const std::string> tests) {
  KillerPhase phase = {std::string(kFast)};
  phase.insert(phase.end(), tests.begin(), tests.end());
  return phase;
}

TestKind LibraryTests::KindOf(std::string_view test) const {
  auto found = kinds.find(test);
  return found == kinds.end() ? TestKind::kUnknown : found->second;
}

std::vector<std::string> LibraryTests::InsideTests() const {
  std::vector<std::string> inside;
  for (const auto &[test, kind] : kinds) {
    if (kind == TestKind::kInside) inside.push_back(test);
  }
  return inside;
}

Killers::Killers(ProgramHost &host, BazelCommand command, std::string directory,
                 std::string output_base)
    : host_(&host),
      command_(std::move(command)),
      directory_(std::move(directory)),
      output_base_(std::move(output_base)) {}

ProgramRequest Killers::Request(std::vector<std::string> arguments) const {
  std::vector<std::string> argv = command_.argv;
  argv.push_back(absl::StrCat("--output_base=", output_base_));
  absl::c_move(arguments, std::back_inserter(argv));
  return {.argv = std::move(argv), .directory = directory_};
}

absl::StatusOr<ProgramOutcome> Killers::Test(
    std::vector<std::string> flags, std::span<const std::string> arguments,
    absl::Duration time_limit) {
  // A label that this platform cannot run is skipped, as `//...` skips it.
  // Without the flag it ends the run before any test.
  //
  // No run names a disk cache: Bazel runs every action again when --disk_cache
  // changes between two builds.
  std::vector<std::string> all = {
      "test",
      "--skip_incompatible_explicit_targets",
      "--test_output=errors",
      std::string(kGuestInTest),
      absl::StrCat("--jobs=", command_.jobs),
      absl::StrCat("--local_test_jobs=", command_.jobs)};
  absl::c_move(flags, std::back_inserter(all));
  absl::c_copy(arguments, std::back_inserter(all));
  ProgramRequest request = Request(std::move(all));
  request.time_limit = time_limit;
  return host_->Run(request);
}

absl::StatusOr<ProgramOutcome> Killers::Run(std::span<const KillerPhase> phases,
                                            absl::Duration time_limit,
                                            bool keep_going) {
  ProgramOutcome outcome;
  for (const KillerPhase &phase : phases) {
    ASSIGN_OR_RETURN(outcome,
                     Test({keep_going ? "--keep_going" : "--notest_keep_going"},
                          phase, time_limit));
    if (outcome.exit_code != 0) break;
  }
  return outcome;
}

absl::StatusOr<bool> Killers::FailsAgain(const std::string &test,
                                         absl::Duration time_limit) {
  std::vector<std::string> tests = {test};
  ASSIGN_OR_RETURN(ProgramOutcome outcome,
                   Test({"--nocache_test_results"}, tests, time_limit));
  return outcome.exit_code != 0;
}

absl::StatusOr<std::optional<std::vector<std::string>>> Killers::AllThatFail(
    std::span<const std::string> tests, absl::Duration time_limit) {
  ASSIGN_OR_RETURN(
      ProgramOutcome outcome,
      Test({"--keep_going", std::string(kSmallAndMedium)}, tests, time_limit));
  if (outcome.exit_code != 0 && outcome.exit_code != kBazelTestsFailed) {
    return std::nullopt;
  }
  return FailedTests(outcome.output);
}

absl::StatusOr<std::vector<std::string>> Killers::Labels(
    std::string_view query) {
  ProgramRequest request =
      Request({"query", std::string(query), "--output=label"});
  request.stdout_only = true;
  ASSIGN_OR_RETURN(std::string output, OutputOfProgram(*host_, request));
  std::vector<std::string> labels;
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    if (line.starts_with("//")) labels.emplace_back(line);
  }
  return labels;
}

absl::StatusOr<std::vector<std::string>> Killers::OutsideTests(
    std::string_view size, std::span<const std::string> daemons) {
  std::string tests =
      absl::StrCat("attr(size, ", size, ", rdeps(//dcfs/... + //test/..., ",
                   SetOf(daemons), "))");
  // Not the manual ones, as `bazel test //test/...` does not take them.
  return Labels(
      absl::StrCat(tests, R"( except attr(tags, "\bmanual\b", )", tests, ")"));
}

absl::StatusOr<LibraryTests> Killers::TestsOf(std::string_view library) {
  LibraryTests tests;
  ASSIGN_OR_RETURN(std::vector<std::string> daemons, Labels(kDaemonQuery));
  ASSIGN_OR_RETURN(std::vector<std::string> outside,
                   OutsideTests("small", daemons));
  ASSIGN_OR_RETURN(tests.usual,
                   Labels(absl::StrCat(kSmallTestsQuery, kTraceTest)));
  absl::c_sort(tests.usual);
  absl::btree_set<std::string> both(tests.usual.begin(), tests.usual.end());
  both.insert(outside.begin(), outside.end());
  std::vector<std::string> all(both.begin(), both.end());
  ProgramRequest request =
      Request({"query", absl::StrCat("filter('^//', deps(", SetOf(all), "))"),
               "--output=graph", "--nograph:factored", "--noimplicit_deps"});
  request.stdout_only = true;
  ASSIGN_OR_RETURN(std::string output, OutputOfProgram(*host_, request));
  LabelGraph graph = ParseLabelGraph(output);
  absl::btree_set<std::string> cut(daemons.begin(), daemons.end());
  for (const std::string &test : all) {
    std::optional<TestKind> kind = KindOfTest(graph, test, library, cut);
    if (kind.has_value()) tests.kinds.emplace(test, *kind);
  }
  absl::c_copy_if(outside, std::back_inserter(tests.outside),
                  [&](const std::string &test) {
                    return tests.KindOf(test) == TestKind::kOutside;
                  });
  auto count = [&](std::string_view size) -> absl::StatusOr<int> {
    ASSIGN_OR_RETURN(std::vector<std::string> larger,
                     OutsideTests(size, daemons));
    return static_cast<int>(larger.size());
  };
  ASSIGN_OR_RETURN(tests.medium, count("medium"));
  ASSIGN_OR_RETURN(tests.large, count("large"));
  ASSIGN_OR_RETURN(tests.enormous, count("enormous"));
  return tests;
}

absl::Status Killers::Expunge() {
  return host_->Run(Request({"clean", "--expunge"})).status();
}

}  // namespace dcfs
