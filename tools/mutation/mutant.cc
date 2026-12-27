// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/mutant.h"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"

namespace dcfs {

std::string OneSpaced(std::string_view text) {
  std::string spaced(text);
  absl::RemoveExtraAsciiWhitespace(&spaced);
  // RemoveExtraAsciiWhitespace keeps the first character of a run.
  for (char &c : spaced) {
    if (absl::ascii_isspace(static_cast<unsigned char>(c))) c = ' ';
  }
  return spaced;
}

std::string MutantKey(const Mutant &mutant) {
  return absl::StrCat(mutant.file, " | ", mutant.function, " | ", mutant.op,
                      " | ", OneSpaced(mutant.before), " | ",
                      OneSpaced(mutant.replacement));
}

absl::StatusOr<std::string> WithMutants(std::string_view source,
                                        std::span<const Mutant> mutants) {
  std::vector<Mutant> ordered(mutants.begin(), mutants.end());
  absl::c_sort(ordered, [](const Mutant &a, const Mutant &b) {
    return a.start < b.start;
  });
  std::string mutated;
  if (absl::c_any_of(ordered, [](const Mutant &mutant) {
        return mutant.operator_name == kDropBranchName;
      })) {
    mutated =
        "#pragma clang diagnostic ignored \"-Wunreachable-code-aggressive\"\n"
        "#line 1\n";
  }
  size_t copied = 0;
  for (const Mutant &mutant : ordered) {
    if (mutant.start < copied || mutant.end > source.size() ||
        source.substr(mutant.start, mutant.end - mutant.start) !=
            mutant.before) {
      return FailedPreconditionErrorBuilder()
             << "a mutant no longer matches " << mutant.file
             << " (generate them again): " << mutant.key;
    }
    absl::StrAppend(&mutated, source.substr(copied, mutant.start - copied),
                    mutant.replacement);
    copied = mutant.end;
  }
  return absl::StrCat(mutated, source.substr(copied));
}

}  // namespace dcfs
