// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/run_mutants.h"

#include <cstddef>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "bedrock/status.h"
#include "re2/re2.h"
#include "tools/mutation/confirm.h"
#include "tools/mutation/killers.h"
#include "tools/mutation/mutant.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/program_host.h"
#include "tools/mutation/reach.h"
#include "tools/mutation/run_limits.h"
#include "tools/mutation/scratch_tree.h"
#include "tools/mutation/verdict.h"

namespace dcfs {
namespace {

// Whether the report says which kind of test notices the mutant: a branch that
// nobody notices can go.
bool TellsWhoNotices(const PlannedMutant &planned) {
  return planned.language == MutantLanguage::kCpp && planned.drops_branch() &&
         !planned.target.empty();
}

// Those of `tests` that saw the side of the mutant's condition that it needs:
// the true side for one that makes the condition always false. A line without
// branch records is judged by the tests that ran it.
std::vector<std::string> ThatSaw(const ReachTable &reach, const Mutant &mutant,
                                 std::span<const std::string> tests) {
  auto line = reach.lines.find(absl::StrCat(mutant.file, ":", mutant.line));
  if (line == reach.lines.end()) return {};
  const std::optional<std::vector<size_t>> &side =
      absl::StrContains(mutant.op, " never ") ? line->second.true_side
                                              : line->second.false_side;
  absl::btree_set<std::string_view> saw;
  for (size_t index : side.has_value() ? *side : line->second.ran) {
    saw.insert(reach.tests[index]);
  }
  std::vector<std::string> out;
  absl::c_copy_if(tests, std::back_inserter(out),
                  [&](const std::string &test) { return saw.contains(test); });
  return out;
}

std::string FailingLines(std::string_view output) {
  // chosen: the lines of a failed expectation, not the whole log of a guest.
  constexpr size_t kShownLines = 12;
  constexpr size_t kShownWidth = 200;
  static const absl::NoDestructor<RE2> kFailing(
      R"(\[  FAILED  \]|Failure|Expected|Actual|Value of|FAIL|failed)");
  std::string shown;
  size_t count = 0;
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    if (!RE2::PartialMatch(line, *kFailing)) continue;
    if (++count > kShownLines) break;
    absl::StrAppend(&shown, count == 1 ? "" : "\n", "    | ",
                    line.substr(0, kShownWidth));
  }
  return shown;
}

class MutantRunner {
 public:
  explicit MutantRunner(const RunInput &input)
      : input_(input),
        options_(input.options),
        killers_(input.host, input.options.bazel, input.tree.source(),
                 input.tree.output_base()),
        limits_(input.surroundings, input.options.deadline) {}

  absl::StatusOr<RunResults> Run() {
    if (options_.baseline && !input_.mutants.empty()) {
      RETURN_IF_ERROR(Baseline());
    }
    RETURN_IF_ERROR(LookAtDiskCache());
    ASSIGN_OR_RETURN(absl::Time start, input_.surroundings.clock());
    // Phase B keeps pointers to the results.
    results_.reserve(input_.mutants.size());
    for (size_t i = 0; i < input_.mutants.size(); ++i) {
      std::vector<int> left;
      for (const PlannedMutant &planned : input_.mutants.subspan(i)) {
        left.push_back(planned.id);
      }
      ASSIGN_OR_RETURN(bool ends, limits_.EndsBefore(left));
      if (ends) break;
      RETURN_IF_ERROR(RunOne(input_.mutants[i]));
    }
    if (!deferred_.empty()) {
      RETURN_IF_ERROR(
          ConfirmDeferred({.killers = killers_,
                           .tree = input_.tree,
                           .limits = limits_,
                           .surroundings = input_.surroundings,
                           .deferred = deferred_,
                           .tests = tests_,
                           .phases = options_.phases,
                           .batch_size = options_.batch_size,
                           .time_limit = options_.time_limit,
                           .settled = [this] { return Settled(); }}));
    }
    ASSIGN_OR_RETURN(absl::Time end, input_.surroundings.clock());
    return RunResults{.results = std::move(results_),
                      .not_run = limits_.not_run(),
                      .seconds = absl::ToDoubleSeconds(end - start)};
  }

  absl::Status Expunge() { return killers_.Expunge(); }

 private:
  // One run of the tests on a mutant.
  struct Attempt {
    ProgramOutcome outcome;
    bool outside_ran = false;
    // Whether every outside test ran, so that a kill by a test that links the
    // library needs no more of them.
    bool complete = true;
  };

  bool outside_tests() const {
    return options_.outside_tests || options_.reach != nullptr;
  }

  absl::StatusOr<const LibraryTests *> TestsOf(const std::string &library) {
    auto found = tests_.find(library);
    if (found == tests_.end()) {
      ASSIGN_OR_RETURN(LibraryTests tests, killers_.TestsOf(library));
      found = tests_.emplace(library, std::move(tests)).first;
    }
    return &found->second;
  }

  absl::Status Baseline() {
    input_.surroundings.log("baseline: the killers on the unmutated tree");
    std::vector<KillerPhase> phases = options_.phases;
    // An outside test that fails here would kill every mutant too.
    absl::btree_set<std::string> outside;
    for (const PlannedMutant &planned : input_.mutants) {
      if (!outside_tests() || !TellsWhoNotices(planned)) continue;
      ASSIGN_OR_RETURN(const LibraryTests *tests, TestsOf(planned.target));
      outside.insert(tests->outside.begin(), tests->outside.end());
    }
    if (!outside.empty()) {
      phases.push_back(SmallTestsPhase(
          std::vector<std::string>(outside.begin(), outside.end())));
    }
    ASSIGN_OR_RETURN(ProgramOutcome outcome,
                     killers_.Run(phases, options_.baseline_time_limit));
    if (outcome.exit_code == 0) return absl::OkStatus();
    return FailedPreconditionErrorBuilder()
           << "the killers fail on the unmutated tree (exit "
           << outcome.exit_code << "), so no mutant can be judged:\n"
           << TailOf(outcome.output);
  }

  absl::Status LookAtDiskCache() {
    if (options_.trim_disk_cache.empty()) return absl::OkStatus();
    ASSIGN_OR_RETURN(kept_, DiskCacheEntries(options_.trim_disk_cache));
    if (!kept_.empty()) return absl::OkStatus();
    // The baseline leaves some, so this is not the cache that Bazel uses, and
    // nothing would be deleted.
    return FailedPreconditionErrorBuilder()
           << "no entry of a disk cache in " << options_.trim_disk_cache
           << " after the baseline: name the directory of --disk_cache";
  }

  absl::Status Settled() {
    if (!options_.trim_disk_cache.empty()) {
      RETURN_IF_ERROR(TrimDiskCacheTo(options_.trim_disk_cache, kept_));
    }
    return input_.save(results_);
  }

  // The outside tests come first. A mutant that one of them kills is then known
  // by the first failure, and one that none kills has run all of them.
  absl::StatusOr<Attempt> RunByKind(const LibraryTests &tests) {
    Attempt attempt;
    if (options_.outside_tests && !tests.outside.empty()) {
      attempt.outside_ran = true;
      std::vector<KillerPhase> outside = {SmallTestsPhase(tests.outside)};
      ASSIGN_OR_RETURN(attempt.outcome,
                       killers_.Run(outside, options_.time_limit));
      if (attempt.outcome.exit_code != 0) return attempt;
    }
    ASSIGN_OR_RETURN(attempt.outcome,
                     killers_.Run(options_.phases, options_.time_limit));
    return attempt;
  }

  absl::StatusOr<Attempt> RunThatSaw(const ReachTable &reach,
                                     const LibraryTests &tests,
                                     const Mutant &mutant) {
    std::vector<std::string> outside = ThatSaw(reach, mutant, tests.outside);
    std::vector<std::string> usual = ThatSaw(reach, mutant, tests.usual);
    std::vector<KillerPhase> phases;
    if (!outside.empty()) phases.push_back(SmallTestsPhase(outside));
    bool trace = std::erase(usual, kTraceTest) > 0;
    if (!usual.empty()) phases.push_back(SmallTestsPhase(usual));
    if (trace) phases.push_back({std::string(kTraceTest)});
    Attempt attempt = {.outcome = {},
                       .outside_ran = !outside.empty(),
                       .complete = outside.size() == tests.outside.size()};
    ASSIGN_OR_RETURN(attempt.outcome,
                     killers_.Run(phases, options_.time_limit));
    return attempt;
  }

  struct Judged {
    Attempt attempt;
    Verdict verdict;
  };

  // What the killer of the last run says alone, if it kills the mutant again.
  absl::StatusOr<std::optional<Judged>> KilledAgain(
      const PlannedMutant &planned) {
    auto last = options_.last_killers.find(IdentityOf(planned));
    if (last == options_.last_killers.end()) return std::nullopt;
    Judged judged;
    std::vector<KillerPhase> alone = {{last->second}};
    ASSIGN_OR_RETURN(judged.attempt.outcome,
                     killers_.Run(alone, options_.time_limit));
    ASSIGN_OR_RETURN(judged.verdict, Judge(planned, judged.attempt.outcome));
    Verdict again = {.status = MutantStatus::kKilled, .killer = last->second};
    if (judged.verdict != again) return std::nullopt;
    return judged;
  }

  absl::StatusOr<Judged> RunAndJudge(const PlannedMutant &planned,
                                     const LibraryTests *absl_nullable tests) {
    if (tests == nullptr) {
      ASSIGN_OR_RETURN(std::optional<Judged> again, KilledAgain(planned));
      if (again.has_value()) return *std::move(again);
    }
    Judged judged;
    ASSIGN_OR_RETURN(judged.attempt, RunTests(planned, tests));
    ASSIGN_OR_RETURN(judged.verdict, Judge(planned, judged.attempt.outcome));
    return judged;
  }

  absl::StatusOr<Attempt> RunTests(const PlannedMutant &planned,
                                   const LibraryTests *absl_nullable tests) {
    if (tests == nullptr) {
      Attempt attempt;
      ASSIGN_OR_RETURN(attempt.outcome,
                       killers_.Run(options_.phases, options_.time_limit));
      return attempt;
    }
    if (options_.reach != nullptr) {
      return RunThatSaw(*options_.reach, *tests, planned.mutant);
    }
    return RunByKind(*tests);
  }

  // The verdict on the mutant, whose text is still in the tree.
  absl::StatusOr<Verdict> Judge(const PlannedMutant &planned,
                                const ProgramOutcome &outcome) {
    Verdict verdict = planned.language == MutantLanguage::kTla
                          ? JudgeTla(outcome)
                          : JudgeCpp(outcome, planned.mutant.file);
    if (verdict.status != MutantStatus::kKilled || verdict.killer.empty() ||
        !NeedsConfirming(planned.language, outcome.output)) {
      return verdict;
    }
    ASSIGN_OR_RETURN(bool again,
                     killers_.FailsAgain(verdict.killer, options_.time_limit));
    if (!again) verdict.status = MutantStatus::kFlaky;
    return verdict;
  }

  // Sets what the result says of who notices.
  absl::Status RecordWho(const LibraryTests &tests, const Attempt &attempt,
                         MutantResult &result) {
    std::vector<std::string> inside = tests.InsideTests();
    result.outside_ran = attempt.outside_ran;
    result.tests_run = TestsRun{
        .inside = static_cast<int>(inside.size()),
        .outside =
            attempt.outside_ran ? static_cast<int>(tests.outside.size()) : 0,
        .outside_small = static_cast<int>(tests.outside.size()),
        .medium = tests.medium,
        .large = tests.large,
        .enormous = tests.enormous};
    if (result.status == MutantStatus::kKilled) {
      result.killer_kind = tests.KindOf(result.killer);
      if (result.killer_kind == TestKind::kInside && options_.count_killers) {
        ASSIGN_OR_RETURN(result.killers,
                         killers_.AllThatFail(inside, options_.time_limit));
      }
    }
    if (options_.reach == nullptr) return absl::OkStatus();
    if (result.status == MutantStatus::kSurvived) {
      result.status = MutantStatus::kUnconfirmed;
    } else if (result.killer_kind == TestKind::kInside && !attempt.complete) {
      result.outside_unknown = true;
    }
    return absl::OkStatus();
  }

  absl::Status RunOne(const PlannedMutant &planned) {
    const LibraryTests *tests = nullptr;
    if (TellsWhoNotices(planned)) {
      ASSIGN_OR_RETURN(tests, TestsOf(planned.target));
    }
    ASSIGN_OR_RETURN(absl::Time start, input_.surroundings.clock());
    std::vector<PlannedMutant> alone = {planned};
    RETURN_IF_ERROR(input_.tree.Write(alone));
    ASSIGN_OR_RETURN(Judged judged, RunAndJudge(planned, tests));
    const auto &[attempt, verdict] = judged;
    MutantResult result = {
        .planned = planned, .status = verdict.status, .killer = verdict.killer};
    if (tests != nullptr) {
      RETURN_IF_ERROR(RecordWho(*tests, attempt, result));
    }
    RETURN_IF_ERROR(input_.tree.Restore());
    ASSIGN_OR_RETURN(absl::Time end, input_.surroundings.clock());
    result.seconds = absl::ToDoubleSeconds(end - start);
    if (result.status == MutantStatus::kError) {
      result.tail = TailOf(attempt.outcome.output);
    }
    if (result.status == MutantStatus::kInvalid &&
        planned.language == MutantLanguage::kTla) {
      result.detail = TlcFailure(attempt.outcome.output);
    }
    Log(result, attempt.outcome.output);
    results_.push_back(std::move(result));
    MutantResult &kept = results_.back();
    if (kept.status == MutantStatus::kUnconfirmed || kept.outside_unknown) {
      deferred_.push_back(&kept);
    }
    return Settled();
  }

  void Log(const MutantResult &result, std::string_view output) const {
    if (options_.show_output && result.status == MutantStatus::kKilled) {
      input_.surroundings.log(FailingLines(output));
    }
    const Mutant &mutant = result.planned.mutant;
    input_.surroundings.log(absl::StrCat(
        "[", results_.size() + 1, "/", input_.mutants.size(), "] mutant ",
        result.planned.id, " ", mutant.file, ":", mutant.line, " ", mutant.op,
        ": ", StatusName(result.status), " (", static_cast<int>(result.seconds),
        "s)", result.killer.empty() ? "" : " by ", result.killer));
  }

  const RunInput &input_;
  const RunOptions &options_;
  Killers killers_;
  RunLimits limits_;
  // The entries of the disk cache that stay.
  absl::btree_set<std::string> kept_;
  // By the library, each asked for when it is first needed.
  absl::btree_map<std::string, LibraryTests> tests_;
  std::vector<MutantResult> results_;
  std::vector<MutantResult *absl_nonnull> deferred_;
};

}  // namespace

absl::StatusOr<RunResults> RunMutants(const RunInput &input) {
  MutantRunner runner(input);
  absl::StatusOr<RunResults> results = runner.Run();
  LogIfFailed(runner.Expunge(), "Bazel's output base may stay");
  return results;
}

}  // namespace dcfs
