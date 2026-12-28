// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/captured_run.h"

// WIFSIGNALED, WTERMSIG and WEXITSTATUS: misc-include-cleaner attributes the
// POSIX macros to this C header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>

#include <span>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "tools/text_files.h"

namespace dcfs {
namespace {

// Reads the one flag `argument` into `run`.
absl::Status ParseFlag(std::string_view argument, CapturedRun &run) {
  std::string_view value = argument;
  if (absl::ConsumePrefix(&value, "--output=")) {
    run.output = value;
  } else if (absl::ConsumePrefix(&value, "--verdict=")) {
    run.verdict = value;
  } else if (absl::ConsumePrefix(&value, "--find=")) {
    run.find = value;
  } else {
    return InvalidArgumentErrorBuilder() << "not a flag: " << argument;
  }
  return absl::OkStatus();
}

int StatusOf(const ProgramRun &run) {
  // As a shell reports a death by signal (bash(1), "Exit Status").
  constexpr int kSignalStatusBase = 128;
  return WIFSIGNALED(run.wait_status)
             ? kSignalStatusBase + WTERMSIG(run.wait_status)
             : WEXITSTATUS(run.wait_status);
}

}  // namespace

absl::StatusOr<CapturedRun> ParseCapturedRun(
    std::span<const std::string> arguments) {
  CapturedRun run;
  while (!arguments.empty() && arguments.front() != "--") {
    RETURN_IF_ERROR(ParseFlag(arguments.front(), run));
    arguments = arguments.subspan(1);
  }
  if (arguments.size() < 2 || run.output.empty() ||
      run.verdict.empty() != run.find.empty()) {
    return InvalidArgumentErrorBuilder()
           << "usage: --output=FILE [--verdict=FILE --find=TEXT] -- PROGRAM "
              "ARG...";
  }
  run.argv.assign(arguments.begin() + 1, arguments.end());
  return run;
}

absl::StatusOr<int> RunCaptured(const CapturedRun &run) {
  ASSIGN_OR_RETURN(ProgramRun ran, RunProgram(run.argv.front(), run.argv,
                                              Capture::kOutput, {.input = ""}));
  int status = StatusOf(ran);
  RETURN_IF_ERROR(WriteTextFile(run.output, ran.output, OldText::kReplaced));
  if (!run.verdict.empty()) {
    bool found = absl::StrContains(ran.output, run.find);
    std::string verdict = absl::StrCat(
        "status=", status, " found=", found ? "true" : "false", "\n");
    RETURN_IF_ERROR(WriteTextFile(run.verdict, verdict, OldText::kReplaced));
    return 0;
  }
  if (status == 0) return 0;
  // Bazel deletes the outputs of an action that fails.
  absl::FPrintF(stderr, "%s", ran.output);
  return status;
}

}  // namespace dcfs
