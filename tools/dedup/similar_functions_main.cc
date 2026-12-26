// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Reports the functions that are nearly the same (similar_functions.h) among
// those defined_functions wrote to each FILE:
//
//   similar_functions OUT FEWEST_TOKENS LEAST_PERCENT FILE...
#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <iterator>
#include <span>
#include <string>
#include <tuple>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "tools/dedup/similar_functions.h"

namespace {

using dcfs::FunctionTokens;

// The arguments before the files.
constexpr size_t kBeforeFiles = 3;

absl::Status Run(std::span<const std::string> args) {
  dcfs::SimilarityLimits limits;
  if (args.size() <= kBeforeFiles ||
      !absl::SimpleAtoi(args[1], &limits.fewest_tokens) ||
      !absl::SimpleAtoi(args[2], &limits.least_percent)) {
    return dcfs::InvalidArgumentErrorBuilder()
           << "usage: similar_functions OUT FEWEST_TOKENS LEAST_PERCENT "
              "FILE...";
  }
  std::vector<FunctionTokens> functions;
  for (const std::string &file : args.subspan(kBeforeFiles)) {
    ASSIGN_OR_RETURN(std::string text, dcfs::ReadFileToString(file), _ << file);
    ASSIGN_OR_RETURN(std::vector<FunctionTokens> more,
                     dcfs::ParseFunctions(text));
    functions.insert(functions.end(), std::make_move_iterator(more.begin()),
                     std::make_move_iterator(more.end()));
  }
  // Every source that includes a header defines the functions in it.
  constexpr auto kWhole = [](const FunctionTokens &function) {
    return std::tie(function.path, function.first_line, function.last_line,
                    function.name, function.tokens);
  };
  std::ranges::sort(functions, {}, kWhole);
  auto repeated = std::ranges::unique(functions, {}, kWhole);
  functions.erase(repeated.begin(), repeated.end());
  return dcfs::WriteStringToFile(
      args[0],
      dcfs::FormatFamilies(functions, dcfs::SimilarPairs(functions, limits)));
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *absl_nonnull> argv_span =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> args(argv_span.begin() + 1, argv_span.end());
  if (absl::Status status = Run(args); !status.ok()) {
    absl::FPrintF(stderr, "similar_functions: %s\n", status.ToString());
    return 1;
  }
  return 0;
}
