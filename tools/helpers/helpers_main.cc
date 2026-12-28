// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Finds the functions, types and macros that we have, before one is written
// again (README.md):
//
//   helpers search TEXT... | helpers header PATH
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "tools/helpers/catalogue.h"
#include "tools/helpers/helper.h"

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *absl_nonnull> argv_span =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> args(argv_span.begin() + 1, argv_span.end());
  absl::StatusOr<std::string> answer =
      dcfs::AnswerHelpers(dcfs::CatalogueLines(), args);
  if (!answer.ok()) {
    absl::FPrintF(stderr, "helpers: %s\n", answer.status().ToString());
    return 1;
  }
  absl::PrintF("%s", *answer);
  return 0;
}
