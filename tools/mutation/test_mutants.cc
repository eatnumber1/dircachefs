// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/test_mutants.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "tools/mutation/mutant.h"
#include "tools/mutation/mutant_record.h"

namespace dcfs {

PlannedMutant TestMutant(const MutantSpec &spec) {
  constexpr size_t kLineBytes = 10;
  size_t start = kLineBytes * static_cast<size_t>(spec.line);
  PlannedMutant planned = {
      .mutant = {.file = spec.file,
                 .function = spec.function,
                 .line = spec.line,
                 .operator_name = spec.operator_name,
                 .op = spec.op.empty() ? spec.operator_name : spec.op,
                 .start = start,
                 .end = start + spec.before.size(),
                 .replacement = spec.after,
                 .before = spec.before,
                 .nth = spec.nth}};
  planned.mutant.key = MutantKey(planned.mutant);
  return planned;
}

PlannedMutant TestDropBranch(int line) {
  PlannedMutant planned =
      TestMutant({.file = "f.cc",
                  .function = "F",
                  .line = line,
                  .operator_name = std::string(kDropBranchName),
                  .op = "drop-branch never if",
                  .before = "a < b",
                  .after = "(a < b) && false"});
  planned.target = "//dcfs:a";
  return planned;
}

std::vector<PlannedMutant> TestMutantsOfTwoFunctions() {
  constexpr int kLines = 8;
  std::vector<PlannedMutant> mutants;
  for (std::string_view function : {"a", "b"}) {
    for (int line = 1; line <= kLines; ++line) {
      for (std::string_view name : {"relational", "constant", "negate"}) {
        mutants.push_back(
            TestMutant({.file = absl::StrCat("dcfs/", function, ".cc"),
                        .function = std::string(function),
                        .line = line,
                        .operator_name = std::string(name),
                        .before = absl::StrCat("x", line),
                        .after = std::string(name)}));
      }
    }
  }
  return mutants;
}

std::vector<std::string> KeysOf(const std::vector<PlannedMutant> &mutants) {
  std::vector<std::string> keys;
  keys.reserve(mutants.size());
  for (const PlannedMutant &planned : mutants) {
    keys.push_back(planned.mutant.key);
  }
  return keys;
}

std::vector<int> IdsOf(const std::vector<PlannedMutant> &mutants) {
  std::vector<int> ids;
  ids.reserve(mutants.size());
  for (const PlannedMutant &planned : mutants) ids.push_back(planned.id);
  return ids;
}

}  // namespace dcfs
