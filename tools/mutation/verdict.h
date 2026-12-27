// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a run of the tests says of a mutant.
#ifndef DCFS_TOOLS_MUTATION_VERDICT_H_
#define DCFS_TOOLS_MUTATION_VERDICT_H_

#include <string>
#include <string_view>
#include <vector>

#include "tools/mutation/mutant_record.h"
#include "tools/mutation/program_host.h"

namespace dcfs {

// Bazel's exit codes, https://bazel.build/run/scripts#exit-codes.
inline constexpr int kBazelBuildFailed = 1;
inline constexpr int kBazelTestsFailed = 3;

struct Verdict {
  MutantStatus status = MutantStatus::kError;
  std::string killer = {};  // the first test that failed

  bool operator==(const Verdict &) const = default;
};

// Every test that Bazel says failed or timed out, in its order.
std::vector<std::string> FailedTests(std::string_view output);

// A build error is the mutant's if a compiler error is in its file. One
// elsewhere is an error of the tools, or a broken tree would make every mutant
// invalid.
Verdict JudgeCpp(const ProgramOutcome &outcome, std::string_view file);

// The outcome of the tests of //formal. A test of a known bug that finds no
// counterexample any more is a killer too. A mutant on which TLC fails, and
// does not find a violation, is invalid.
Verdict JudgeTla(const ProgramOutcome &outcome);

// The line in which TLC says that it failed, as opposed to finding a violation,
// in what the first failed test printed. Empty if there is none.
std::string TlcFailure(std::string_view output);

// Whether a kill must be seen again without the cached result. TLC always finds
// the same, so for TLA+ only a time limit, which a busy machine can cause.
bool NeedsConfirming(MutantLanguage language, std::string_view output);

// The end of the output, which an error of the tools is recorded with.
std::string TailOf(std::string_view output);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_VERDICT_H_
