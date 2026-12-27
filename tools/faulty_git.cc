// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The git of a test that asks what a hook does when git fails: it adds a letter
// to the file GIT_CALLS, fails if that makes FAIL_AT of them, and is otherwise
// the git at REAL_GIT.

// WEXITSTATUS: misc-include-cleaner attributes the POSIX macros to this C
// header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>

#include <cstddef>
#include <span>
#include <string>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/environment.h"
#include "bedrock/span_of.h"
#include "bedrock/subprocess.h"
#include "tools/text_files.h"

namespace {

using dcfs::ProgramRun;
using dcfs::RunProgram;

// git exits 1 for "no", and with others when it fails.
constexpr int kFails = 3;

absl::StatusOr<int> Run(const std::vector<std::string> &argv) {
  ASSIGN_OR_RETURN(auto environment, dcfs::ReadEnvironment());
  const std::string &calls = environment["GIT_CALLS"];
  RETURN_IF_ERROR(dcfs::WriteTextFile(calls, "x", dcfs::OldText::kKept));
  ASSIGN_OR_RETURN(std::string made, dcfs::ReadTextFile(calls));
  if (absl::StrCat(made.size()) == environment["FAIL_AT"]) return kFails;
  ASSIGN_OR_RETURN(ProgramRun run, RunProgram(environment["REAL_GIT"], argv,
                                              dcfs::Capture::kNothing));
  return WEXITSTATUS(run.wait_status);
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
      Run(std::vector<std::string>(args.begin(), args.end()));
  if (status.ok()) return *status;
  absl::FPrintF(stderr, "faulty_git: %s\n", status.status().ToString());
  return kFails;
}
