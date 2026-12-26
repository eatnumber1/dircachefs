// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The program that header_uses.bzl runs for each source (WriteHeaderUses).
#include <cstddef>
#include <span>
#include <string>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "bedrock/span_of.h"
#include "llvm/Support/raw_ostream.h"
#include "tools/licence_use/header_uses.h"

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> arguments(argv_span.begin() + 1, argv_span.end());
  absl::Status written = dcfs::WriteHeaderUses(arguments);
  if (written.ok()) return 0;
  llvm::errs() << "header_uses: " << written.ToString() << "\n";
  return 1;
}
