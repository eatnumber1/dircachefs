// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The mutants that `generate` writes and the results that `run` writes: JSON
// files that the jobs of a workflow hand to each other, and that one week's run
// leaves for the next.
#ifndef DCFS_TOOLS_MUTATION_MUTANT_RECORD_H_
#define DCFS_TOOLS_MUTATION_MUTANT_RECORD_H_

#include <compare>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "tools/mutation/mutant.h"

namespace dcfs {

enum class MutantLanguage { kCpp, kTla };

// "cpp" and "tla".
std::string_view LanguageName(MutantLanguage language);
std::optional<MutantLanguage> LanguageNamed(std::string_view name);

struct PlannedMutant {
  Mutant mutant = {};
  // From 1, in the order of the file.
  int id = 0;
  MutantLanguage language = MutantLanguage::kCpp;
  // The library that the C++ file belongs to.
  std::string target = {};
  // Why it is equivalent to the source, if equivalent.txt says so.
  std::string reason = {};

  bool drops_branch() const { return mutant.operator_name == kDropBranchName; }
};

// What names a mutant from one run to the next. It has no line and no id.
struct MutantIdentity {
  MutantLanguage language = MutantLanguage::kCpp;
  std::string key;
  int nth = 1;

  auto operator<=>(const MutantIdentity &) const = default;
};
MutantIdentity IdentityOf(const PlannedMutant &planned);

enum class MutantStatus {
  kKilled,
  kSurvived,
  kInvalid,     // it does not compile, or TLC cannot evaluate it
  kSuppressed,  // equivalent.txt lists it, so it did not run
  kError,       // the tools failed, which tells nothing of it
  kFlaky,       // the test that failed on it passed when it ran again
  // Some tests of --reach passed, and the run ended before the others ran.
  kUnconfirmed,
};
std::string_view StatusName(MutantStatus status);

// How a test reaches the library that has the mutant.
enum class TestKind {
  kInside,   // its own binary links the library
  kOutside,  // only through a finished daemon
  kUnknown,  // it is not in the build graph that was asked for
};

// How far the tests reach that a mutant of drop-branch got through.
struct TestsRun {
  int inside = 0;
  int outside = 0;        // the small outside tests that ran
  int outside_small = 0;  // those there are
  // The outside tests that never run on a mutant.
  int medium = 0;
  int large = 0;
  int enormous = 0;

  auto operator<=>(const TestsRun &) const = default;
};

struct MutantResult {
  PlannedMutant planned = {};
  MutantStatus status = MutantStatus::kSurvived;
  double seconds = 0;
  std::string killer = {};  // the first test that failed

  // Of a mutant of drop-branch.
  std::optional<TestKind> killer_kind = std::nullopt;
  // The tests that link the library and fail, if they were counted.
  std::optional<std::vector<std::string>> killers = std::nullopt;
  bool outside_ran = false;
  // It has a killer, and an outside test may be another.
  bool outside_unknown = false;
  // How many mutants were in the tree when every outside test passed.
  std::optional<int> outside_confirmed_in = std::nullopt;
  std::optional<TestsRun> tests_run = std::nullopt;

  std::string tail = {};    // of what an error printed
  std::string detail = {};  // the line in which TLC says what is invalid
};

std::string MutantsJson(std::span<const PlannedMutant> mutants);
absl::StatusOr<std::vector<PlannedMutant>> ParseMutants(std::string_view json);

std::string ResultsJson(std::span<const MutantResult> results);
absl::StatusOr<std::vector<MutantResult>> ParseResults(std::string_view json);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_MUTANT_RECORD_H_
