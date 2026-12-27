// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What githooks_test puts at tools/bazel in a scratch repository. It logs its
// arguments to FAKE_BAZEL_LOG, prints noise as Bazel does, and then fails, if
// FAKE_BAZEL_FAILS is set, or has "built" what the directory BUILT holds:
// bazel-bin is a link to it.

#include <cstddef>
#include <span>
#include <string>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "bedrock/environment.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls.h"
#include "tools/text_files.h"

namespace {

absl::StatusOr<int> Run(const std::vector<std::string> &args) {
  ASSIGN_OR_RETURN(auto environment, dcfs::ReadEnvironment());
  RETURN_IF_ERROR(dcfs::WriteTextFile(
      environment["FAKE_BAZEL_LOG"],
      absl::StrCat(absl::StrJoin(args, " "), "\n"), dcfs::OldText::kKept));
  absl::FPrintF(stderr, "INFO: Streaming build results to: https://bb/inv/1\n");
  if (!environment["FAKE_BAZEL_FAILS"].empty()) {
    absl::FPrintF(stderr, "ERROR: the build broke\n");
    return 1;
  }
  absl::Status linked =
      dcfs::syscalls::symlink(environment["BUILT"], "bazel-bin");
  if (!absl::IsAlreadyExists(linked)) RETURN_IF_ERROR(linked);
  return 0;
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *absl_nonnull> args =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  absl::StatusOr<int> status =
      Run(std::vector<std::string>(args.begin() + 1, args.end()));
  if (status.ok()) return *status;
  absl::FPrintF(stderr, "fake_hook_bazel: %s\n", status.status().ToString());
  return 2;
}
