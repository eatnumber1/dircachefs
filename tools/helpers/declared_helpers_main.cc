// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes to OUT the helpers of the header that a compiler command parses
// (declared_helpers.h), for catalogue_source to read:
//
//   declared_helpers OUT HEADER TARGET COMPILER ARGUMENT...
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "tools/helpers/declared_helpers.h"
#include "tools/helpers/helper.h"

namespace {

absl::Status Run(const std::vector<std::string> &args) {
  constexpr size_t kBeforeCommand = 3;
  if (args.size() <= kBeforeCommand) {
    return dcfs::InvalidArgumentErrorBuilder()
           << "usage: declared_helpers OUT HEADER TARGET COMPILER ARGUMENT...";
  }
  ASSIGN_OR_RETURN(
      std::vector<dcfs::Helper> helpers,
      dcfs::DeclaredHelpers(
          args[1], args[2],
          std::vector<std::string>(args.begin() + kBeforeCommand, args.end())));
  return dcfs::WriteStringToFile(args[0], dcfs::FormatHelpers(helpers));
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
    absl::FPrintF(stderr, "declared_helpers: %s\n", status.ToString());
    return 1;
  }
  return 0;
}
