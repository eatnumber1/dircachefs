// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The second half of a run with --reach.
//
// The first half ran, for each mutant, the tests that saw the side of its
// condition that the mutant needs. A kill there is a kill. This half judges the
// others by every test, several mutants in one tree. If some test fails, the
// batch is split in two until the mutant that fails it is alone. A batch that
// passes proves nothing, because one mutant can hide another (an early return
// that is always taken hides all that follows it): each of its mutants then
// runs alone, and only that makes it a survivor.
#ifndef DCFS_TOOLS_MUTATION_CONFIRM_H_
#define DCFS_TOOLS_MUTATION_CONFIRM_H_

#include <cstddef>
#include <span>
#include <string>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/time/time.h"
#include "tools/mutation/killers.h"
#include "tools/mutation/mutant.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/run_limits.h"
#include "tools/mutation/scratch_tree.h"

namespace dcfs {

// Whether the two are of one condition or of texts that overlap, and so cannot
// be in one tree.
bool Overlap(const Mutant &a, const Mutant &b);

// The mutants in batches of at most `size`, without an overlap in any.
std::vector<std::vector<MutantResult *absl_nonnull>> Batches(
    std::span<MutantResult *absl_nonnull const> mutants, size_t size);

struct ConfirmInput {
  Killers &killers;
  ScratchTree &tree;
  RunLimits &limits;
  const RunSurroundings &surroundings;
  // Those that the first half did not settle: kUnconfirmed if no test failed,
  // or killed by a test that links the library while some outside test has not
  // run.
  std::span<MutantResult *absl_nonnull const> deferred;
  // By the library.
  const absl::btree_map<std::string, LibraryTests> &tests;
  std::span<const KillerPhase> phases;
  size_t batch_size;
  absl::Duration time_limit;
  // After each batch: the results are worth keeping.
  absl::FunctionRef<absl::Status()> settled;
};
absl::Status ConfirmDeferred(const ConfirmInput &input);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_CONFIRM_H_
