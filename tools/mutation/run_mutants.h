// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs the mutants, one at a time, in a copy of the tree.
#ifndef DCFS_TOOLS_MUTATION_RUN_MUTANTS_H_
#define DCFS_TOOLS_MUTATION_RUN_MUTANTS_H_

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "tools/mutation/killers.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/program_host.h"
#include "tools/mutation/reach.h"
#include "tools/mutation/report.h"
#include "tools/mutation/run_limits.h"
#include "tools/mutation/scratch_tree.h"

namespace dcfs {

struct RunOptions {
  BazelCommand bazel;
  std::vector<KillerPhase> phases;
  absl::Duration time_limit;  // of one run of the tests on a mutant
  absl::Duration baseline_time_limit;
  bool baseline = true;
  // After it no mutant starts.
  std::optional<absl::Time> deadline = std::nullopt;

  // Of the mutants of drop-branch: whether the small tests of the finished
  // daemon run first, so that the report can say who notices, and whether every
  // test that links the library runs, to count those that fail.
  bool outside_tests = false;
  bool count_killers = false;
  // If given, the tests that saw the side that a mutant needs run first, and
  // what they do not kill is confirmed in batches (confirm.h).
  const ReachTable *absl_nullable reach = nullptr;
  size_t batch_size = 1;

  // The test that killed each mutant the last time. It runs alone first, and
  // its kill, confirmed as any other, is the verdict. Else all the tests run
  // and judge the mutant, so that the order changes no verdict. Not for a
  // mutant of drop-branch, whose report says which kind of test notices.
  absl::btree_map<MutantIdentity, std::string> last_killers = {};

  // A Bazel disk cache that nothing else uses, from which what each mutant adds
  // is deleted after it. Empty for none.
  std::string trim_disk_cache = {};
  // Whether the log has the failing lines of a test that kills a mutant.
  bool show_output = false;
};

struct RunInput {
  std::span<const PlannedMutant> mutants;
  const RunOptions &options;
  ProgramHost &host;
  // It holds the copy of the tree.
  ScratchTree &tree;
  const RunSurroundings &surroundings;
  // Is given the results so far after each mutant, so that a run that is cut
  // leaves them.
  absl::FunctionRef<absl::Status(std::span<const MutantResult>)> save;
};

struct RunResults {
  std::vector<MutantResult> results;
  NotRun not_run;
  double seconds = 0;  // without the baseline
};

// First runs the tests on the tree without a mutant, which must pass: else
// every mutant would look killed. That also warms the caches of the copy, so
// that the first mutant does not pay for the build. The error is one of the
// tools.
absl::StatusOr<RunResults> RunMutants(const RunInput &input);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_RUN_MUTANTS_H_
