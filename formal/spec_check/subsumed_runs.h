// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the configurations of the TLC runs say of each other.
#ifndef DCFS_FORMAL_SPEC_CHECK_SUBSUMED_RUNS_H_
#define DCFS_FORMAL_SPEC_CHECK_SUBSUMED_RUNS_H_

#include <span>
#include <string>
#include <vector>

#include "absl/container/btree_set.h"
#include "formal/spec_check/tlc_runs.h"

namespace dcfs {

// A run and its configuration, as TLC's own reader has it.
struct ConfiguredRun {
  TlcRun run;
  absl::btree_set<std::string> invariants;
  absl::btree_set<std::string> properties;
  // Empty if it has none.
  std::string view;
  // Every other entry, with its value: the constants, the constraints, the
  // symmetry, the specification.
  absl::btree_set<std::string> others;
};

// A line for each run that checks nothing that another run does not: a test
// that may go, with a Weakens line that names the other. The other has the same
// specification, modules, constants, constraints and expected outcome, no fewer
// invariants and properties, and explores every state that the run does: it has
// no VIEW, which merges states, or the same VIEW and as many workers, since a
// VIEW keeps the first state it meets of those it merges. A run that expects a
// failure passes on any one check that fails, so only one with the same checks
// and VIEW stands for it. Different VIEWs and symmetries are not compared.
std::vector<std::string> SubsumedRuns(std::span<const ConfiguredRun> runs);

// A line for each configuration whose VIEW nothing shows to be sound. One of
// the dcfs.tla model has to check EpochSnapshotCurrent: its views forget D's
// epoch and the slots' snapshots of it (formal/MC.tla, EpochView). Another
// model has to be in kCountedViews (subsumed_runs.cc), and its configuration
// may check no temporal property, which may tell apart states that the view
// merges. Not a known bug's: its model is not the code's, and its test fails if
// the view hides the bug.
std::vector<std::string> ViewsWithoutTheirCheck(
    std::span<const ConfiguredRun> runs);

}  // namespace dcfs

#endif  // DCFS_FORMAL_SPEC_CHECK_SUBSUMED_RUNS_H_
