// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The launcher of tools/README.md, section "stage": runs the test it is given
// as its arguments, staged and as CI's user when it is root, as it is when it
// is not. It ends with the test's exit code, or 128 and the signal that ended
// the test.
//
//   bazel test --run_under=//tools:stage TEST...
// WIFEXITED, WEXITSTATUS, WIFSIGNALED and WTERMSIG: misc-include-cleaner
// attributes the POSIX macros to this C header (docs/style.md, "A POSIX
// macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>

#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "tools/stage.h"

namespace {

// The status of a launcher that did not run the test: what 127 means to a
// shell, a program that cannot be run.
constexpr int kNotRun = 127;

// The exit code the launcher ends with: the test's own, or for a death by a
// signal what a shell reports for it, which is what test-setup.sh sees of the
// test when no launcher runs it.
int ExitCodeOf(int wait_status) {
  // What a shell reports for a death by a signal: 128 and the signal.
  constexpr int kSignalExit = 128;
  return WIFSIGNALED(wait_status) ? kSignalExit + WTERMSIG(wait_status)
                                  : WEXITSTATUS(wait_status);
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main() {
  absl::StatusOr<int> status =
      dcfs::RunLauncher("/proc/self/cmdline", dcfs::StageOperations());
  if (!status.ok()) {
    absl::FPrintF(stderr, "stage: %s\n", status.status().ToString());
    return kNotRun;
  }
  return ExitCodeOf(*status);
}
