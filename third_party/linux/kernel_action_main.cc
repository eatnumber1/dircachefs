// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The program of the actions of linux.bzl (kernel_tree.h).
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "third_party/linux/kernel_tree.h"

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *absl_nonnull> argv_span =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> arguments(argv_span.begin() + 1, argv_span.end());
  absl::StatusOr<dcfs::KernelAction> action =
      dcfs::ParseKernelAction(arguments);
  absl::Status status =
      action.ok() ? dcfs::RunKernelAction(*action) : action.status();
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "kernel_action: %v\n", status);
  return 1;
}
