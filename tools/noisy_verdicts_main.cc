// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The determinism check of the noisy job (tools/noisy_verdicts.h):
//
//   noisy_verdicts --testlogs=DIR
//
// DIR is Bazel's testlogs directory (`readlink -f bazel-testlogs`). Exit
// status 0: every target's runs agree. 1: some target's runs differ, each
// named with its differing lines on standard error. 2: a usage error or a
// log that could not be read.
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "tools/noisy_verdicts.h"

namespace {

constexpr char kUsage[] = "usage: noisy_verdicts --testlogs=DIR\n";
constexpr std::string_view kFlag = "--testlogs=";
constexpr int kDiffer = 1;
constexpr int kNoVerdict = 2;

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string_view> args(argv_span.begin(), argv_span.end());
  constexpr int kArguments = 2;
  if (argc != kArguments || !args[1].starts_with(kFlag)) {
    absl::FPrintF(stderr, "%s", kUsage);
    return kNoVerdict;
  }
  absl::StatusOr<std::vector<std::string>> problems =
      dcfs::CompareNoisyVerdicts(args[1].substr(kFlag.size()));
  if (!problems.ok()) {
    absl::FPrintF(stderr, "noisy_verdicts: %s\n", problems.status().ToString());
    return kNoVerdict;
  }
  for (const std::string &problem : *problems) {
    absl::FPrintF(stderr, "%s\n", problem);
  }
  if (!problems->empty()) {
    absl::FPrintF(stderr,
                  "noisy_verdicts: %d target(s) printed different verdicts in "
                  "runs that had the same inputs\n",
                  problems->size());
    return kDiffer;
  }
  return 0;
}
