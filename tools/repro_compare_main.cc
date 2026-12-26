// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Compares two builds of each output byte for byte (tools/repro_compare.h):
//
//   repro_compare A B [A B ...]
//
// The exit code is 0 when every pair is identical, 1 when one differs (each
// difference is reported on standard error) or a file cannot be read, and 2
// for a usage error.
#include <fcntl.h>

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "tools/repro_compare.h"

namespace {

absl::StatusOr<std::string> ReadFile(const std::string &path) {
  ASSIGN_OR_RETURN(dcfs::FileDescriptor fd,
                   dcfs::syscalls::open(path, O_RDONLY));
  return dcfs::ReadAll(fd);
}

absl::StatusOr<std::optional<std::string>> Difference(
    const std::string &first, const std::string &second) {
  ASSIGN_OR_RETURN(std::string first_bytes, ReadFile(first));
  ASSIGN_OR_RETURN(std::string second_bytes, ReadFile(second));
  return dcfs::BuildDifference({.path = first, .bytes = first_bytes},
                               {.path = second, .bytes = second_bytes});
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
  if (args.empty() || args.size() % 2 != 0) {
    absl::FPrintF(stderr, "usage: repro_compare A B [A B ...]\n");
    return 2;
  }
  int exit_code = 0;
  for (size_t i = 0; i < args.size(); i += 2) {
    absl::StatusOr<std::optional<std::string>> difference =
        Difference(args[i], args[i + 1]);
    if (!difference.ok()) {
      absl::FPrintF(stderr, "repro_compare: %s\n",
                    difference.status().ToString());
      return 1;
    }
    if (!difference->has_value()) continue;
    absl::FPrintF(stderr, "%s", **difference);
    exit_code = 1;
  }
  return exit_code;
}
