// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// One change that the mutation tester makes to a source.
#ifndef DCFS_TOOLS_MUTATION_MUTANT_H_
#define DCFS_TOOLS_MUTATION_MUTANT_H_

#include <cstddef>
#include <span>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs {

// The operator that makes the condition of a branch constant.
inline constexpr std::string_view kDropBranchName = "drop-branch";

// Lines of a file, from 1; both ends are in the range.
struct LineRange {
  int first = 0;
  int last = 0;
};

// The bytes [start, end) of `file`, which are `before`, become `replacement`.
struct Mutant {
  std::string file = {};
  std::string function = {};
  int line = 0;
  // What the report counts by.
  std::string operator_name = {};
  // The operator with what it did: "relational < -> <=".
  std::string op = {};
  size_t start = 0;
  size_t end = 0;
  std::string replacement = {};
  std::string before = {};
  // What names the mutant after edits elsewhere in the file. It has no line.
  std::string key = {};
  // Its place among the mutants of the file that have its key, from 1.
  int nth = 1;
};

// The text with each run of whitespace made one space, as a key has it.
std::string OneSpaced(std::string_view text);

std::string MutantKey(const Mutant &mutant);

// `source` with each of the mutants, of which no two overlap. The error is a
// mutant whose text is not in the source at its place.
//
// clang's -Wunreachable-code, which our builds make an error, reports the code
// that a constant condition leaves dead, wherever that is. So a source with a
// mutant of drop-branch begins with a pragma that turns the warning off, and
// with a `#line` that gives the lines their numbers back.
absl::StatusOr<std::string> WithMutants(std::string_view source,
                                        std::span<const Mutant> mutants);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_MUTANT_H_
