// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The key of CI's kernel cache (tools/ci_kernel_key.h), as a line for
// $GITHUB_OUTPUT: `hash=<hex>`.
//   python3 -I tools/agents/bazel_gate.py bazel run //tools:ci_kernel_key --
//       [BAZEL FLAGS...] >>"$GITHUB_OUTPUT"
// The flags (`--config=asan`) are those of the job's build of the kernels; the
// labels are DCFS_KERNEL_TARGETS, which the build step uses too. All of it is
// in the library, which has the tests; this is the glue.
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "tools/base/environment.h"
#include "tools/ci_kernel_key.h"

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string_view> args(argv_span.begin(), argv_span.end());
  auto environment = dcfs::ReadEnvironment();
  if (!environment.ok()) {
    absl::FPrintF(stderr, "ci_kernel_key: %s\n",
                  environment.status().ToString());
    return 1;
  }
  std::vector<std::string> flags(args.begin() + 1, args.end());
  absl::StatusOr<dcfs::KernelKeyRequest> request =
      dcfs::KernelKeyRequestFrom(flags, *environment);
  if (!request.ok()) {
    absl::FPrintF(stderr, "ci_kernel_key: %s\n", request.status().ToString());
    return 1;
  }
  dcfs::ProcessKernelKeyHost host((*environment)["PATH"], request->workspace);
  absl::StatusOr<std::string> key = dcfs::KernelKey(*request, host);
  if (!key.ok()) {
    absl::FPrintF(stderr, "ci_kernel_key: %s\n", key.status().ToString());
    return 1;
  }
  absl::FPrintF(stdout, "hash=%s\n", *key);
  return 0;
}
