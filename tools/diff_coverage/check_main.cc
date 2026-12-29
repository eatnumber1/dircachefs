// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// @bedrock//tools/coverage:diff_coverage with what dcfs always tells it. An
// option that is given again takes the place of one of these. So does a
// --prefix, of all the directories: the presubmit names the files that its
// coverage run judges, and the others have no record there.
#include <cstddef>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/strings/match.h"
#include "bedrock/span_of.h"
#include "tools/coverage/diff_coverage_command.h"

namespace {

constexpr std::string_view kOptions[] = {
    "--namespace=dcfs",
    "--lcov=bazel-coverage-out/_coverage/_coverage_report.dat",
    "--exemptions=docs/coverage.md",
    // Reproducers, which run by hand or in manual tests.
    "--unmeasured=tools/kernel_bugs/",
    // What only proofs use: no program runs it.
    "--unmeasured=tools/parser_proof/proof_only/",
    "--unmeasured=tools/sqlite_proof/proof_only/",
};
constexpr std::string_view kDirectories[] = {
    "--prefix=dcfs/",
    "--prefix=bench/",
    "--prefix=tools/",
};

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  std::vector<std::string> arguments(std::begin(kOptions), std::end(kOptions));
  std::span<char *absl_nonnull> words =
      dcfs::SpanOf(argv, static_cast<size_t>(argc)).subspan(1);
  arguments.insert(arguments.end(), words.begin(), words.end());
  if (absl::c_none_of(words, [](std::string_view word) {
        return absl::StartsWith(word, "--prefix=");
      })) {
    arguments.insert(arguments.end(), std::begin(kDirectories),
                     std::end(kDirectories));
  }
  return bedrock::DiffCoverageCommand(arguments);
}
