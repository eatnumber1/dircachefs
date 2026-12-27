// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/confirm.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/time/time.h"
#include "tools/mutation/killers.h"
#include "tools/mutation/mutant.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/program_host.h"
#include "tools/mutation/run_limits.h"
#include "tools/mutation/verdict.h"

namespace dcfs {
namespace {

using Batch = std::vector<MutantResult *absl_nonnull>;

// Two runs of a batch and not one: a mutant that an outside test kills is out
// of the second.
enum class Step {
  kOutside,  // the outside tests of every mutant
  kUsual,    // then the usual killers of those that still survive
  kAlone,    // then every test for each of them alone
};

class Confirmer {
 public:
  explicit Confirmer(const ConfirmInput &input) : input_(input) {}

  absl::Status Confirm(Step step) {
    size_t size = step == Step::kAlone ? 1 : input_.batch_size;
    for (Batch &batch : Batches(MutantsFor(step), size)) {
      RETURN_IF_ERROR(Settle(step, std::move(batch)));
    }
    return absl::OkStatus();
  }

 private:
  const LibraryTests &TestsOf(const MutantResult &result) const {
    return input_.tests.at(result.planned.target);
  }

  Batch MutantsFor(Step step) const {
    Batch mutants;
    for (MutantResult *result : input_.deferred) {
      bool wanted = step == Step::kOutside
                        ? !TestsOf(*result).outside.empty()
                        : result->status == MutantStatus::kUnconfirmed;
      if (wanted) mutants.push_back(result);
    }
    return mutants;
  }

  std::vector<KillerPhase> PhasesFor(Step step, const Batch &batch) const {
    std::vector<KillerPhase> phases;
    if (step != Step::kUsual) {
      absl::btree_set<std::string> outside;
      for (const MutantResult *result : batch) {
        const std::vector<std::string> &tests = TestsOf(*result).outside;
        outside.insert(tests.begin(), tests.end());
      }
      std::vector<std::string> all(outside.begin(), outside.end());
      if (!all.empty()) phases.push_back(SmallTestsPhase(all));
    }
    if (step != Step::kOutside) {
      absl::c_copy(input_.phases, std::back_inserter(phases));
    }
    return phases;
  }

  // Runs the batch, and its halves if a test fails.
  absl::Status Settle(Step step, Batch whole) {
    std::vector<Batch> left = {std::move(whole)};
    while (!left.empty()) {
      Batch batch = std::move(left.back());
      left.pop_back();
      std::vector<int> ids;
      for (const MutantResult *result : batch) {
        ids.push_back(result->planned.id);
      }
      ASSIGN_OR_RETURN(bool ends, input_.limits.EndsBefore(ids));
      if (ends) continue;
      ASSIGN_OR_RETURN(bool passed, RunBatch(step, batch, ids));
      RETURN_IF_ERROR(input_.settled());
      if (passed || batch.size() == 1) continue;
      auto half = batch.begin() + static_cast<std::ptrdiff_t>(batch.size() / 2);
      left.emplace_back(half, batch.end());
      left.emplace_back(batch.begin(), half);
    }
    return absl::OkStatus();
  }

  // Whether every test passed.
  absl::StatusOr<bool> RunBatch(Step step, const Batch &batch,
                                std::span<const int> ids) {
    // chosen: enough ids to find the batch by.
    constexpr size_t kShownIds = 5;
    std::vector<PlannedMutant> mutants;
    for (const MutantResult *result : batch) mutants.push_back(result->planned);
    ASSIGN_OR_RETURN(absl::Time start, input_.surroundings.clock());
    RETURN_IF_ERROR(input_.tree.Write(mutants));
    ASSIGN_OR_RETURN(
        ProgramOutcome outcome,
        input_.killers.Run(PhasesFor(step, batch), input_.time_limit,
                           /*keep_going=*/true));
    bool passed = outcome.exit_code == 0;
    if (!passed && batch.size() == 1) {
      RETURN_IF_ERROR(RecordFailure(step, outcome, *batch.front()));
    }
    RETURN_IF_ERROR(input_.tree.Restore());
    ASSIGN_OR_RETURN(absl::Time end, input_.surroundings.clock());
    double seconds = absl::ToDoubleSeconds(end - start);
    input_.surroundings.log(absl::StrCat(
        "batch of ", batch.size(), " mutants (ids ",
        absl::StrJoin(ids.first(std::min(ids.size(), kShownIds)), ","),
        ids.size() > kShownIds ? ",...): " : "): ",
        passed ? "all pass" : absl::StrCat("exit ", outcome.exit_code), " (",
        static_cast<int>(seconds), "s)"));
    for (MutantResult *result : batch) {
      result->seconds += seconds / static_cast<double>(batch.size());
      if (passed) RecordPass(step, batch.size(), *result);
    }
    return passed;
  }

  static void RecordPass(Step step, size_t batch_size, MutantResult &result) {
    if (step != Step::kUsual) {
      result.outside_ran = true;
      result.outside_confirmed_in = static_cast<int>(batch_size);
      result.outside_unknown = false;
    }
    bool was_alone =
        batch_size == 1 && result.outside_confirmed_in.value_or(1) == 1;
    if (step == Step::kAlone || (step == Step::kUsual && was_alone)) {
      result.status = MutantStatus::kSurvived;
    }
  }

  // The outcome of a run with the mutant alone in the tree.
  absl::Status RecordFailure(Step step, const ProgramOutcome &outcome,
                             MutantResult &result) {
    if (step == Step::kOutside) result.outside_ran = true;
    Verdict verdict = JudgeCpp(outcome, result.planned.mutant.file);
    bool named =
        verdict.status == MutantStatus::kKilled && !verdict.killer.empty();
    bool again = true;
    if (named) {
      ASSIGN_OR_RETURN(
          again, input_.killers.FailsAgain(verdict.killer, input_.time_limit));
    }
    if (result.status == MutantStatus::kKilled && !(named && again)) {
      // An error, or a failure that did not repeat, tells nothing of the
      // outside tests, and the kill of the first half stands.
      result.outside_unknown = true;
      return absl::OkStatus();
    }
    result.outside_unknown = false;
    result.status = again ? verdict.status : MutantStatus::kFlaky;
    result.killer = verdict.killer;
    if (result.status == MutantStatus::kKilled) {
      result.killer_kind = TestsOf(result).KindOf(verdict.killer);
      result.killers = std::nullopt;
    }
    if (result.status == MutantStatus::kError) {
      result.tail = TailOf(outcome.output);
    }
    return absl::OkStatus();
  }

  const ConfirmInput &input_;
};

}  // namespace

bool Overlap(const Mutant &a, const Mutant &b) {
  if (a.file != b.file) return false;
  return (a.start < b.end && b.start < a.end) ||
         (a.start == b.start && a.end == b.end);
}

std::vector<std::vector<MutantResult *absl_nonnull>> Batches(
    std::span<MutantResult *absl_nonnull const> mutants, size_t size) {
  std::vector<Batch> batches;
  Batch left(mutants.begin(), mutants.end());
  while (!left.empty()) {
    Batch batch;
    Batch rest;
    for (MutantResult *result : left) {
      bool fits =
          batch.size() < size &&
          absl::c_none_of(
              batch,
              [&](const MutantResult *absl_nonnull other) {
                return Overlap(result->planned.mutant, other->planned.mutant);
              });
      (fits ? batch : rest).push_back(result);
    }
    batches.push_back(std::move(batch));
    left = std::move(rest);
  }
  return batches;
}

absl::Status ConfirmDeferred(const ConfirmInput &input) {
  Confirmer confirmer(input);
  for (Step step : {Step::kOutside, Step::kUsual, Step::kAlone}) {
    RETURN_IF_ERROR(confirmer.Confirm(step));
  }
  return absl::OkStatus();
}

}  // namespace dcfs
