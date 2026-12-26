// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The program of every tlc_test (third_party/tlaplus/tlc.bzl): prints what TLC
// printed in the rule's action and checks its outcome against the expected one
// (tools/tlc_test_runner.h). The rule names the options file in
// $DCFS_TLC_TEST_OPTIONS. The exit code is 0 for a pass, 1 for a failure and 2
// when there is no run to judge.
#include <cstdio>
#include <string>
#include <string_view>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "tools/script_test.h"
#include "tools/tlc_test_runner.h"

namespace {

constexpr int kFailed = 1;
constexpr int kNoVerdict = 2;

absl::StatusOr<dcfs::TlcVerdict> Run() {
  std::string options_path = dcfs::ScriptEnv("DCFS_TLC_TEST_OPTIONS");
  if (options_path.empty()) {
    return dcfs::InvalidArgumentErrorBuilder()
           << "DCFS_TLC_TEST_OPTIONS is not set";
  }
  ASSIGN_OR_RETURN(std::string text, dcfs::ReadFileToString(options_path));
  ASSIGN_OR_RETURN(dcfs::TlcTestOptions options,
                   dcfs::ParseTlcTestOptions(text));
  ASSIGN_OR_RETURN(std::string recorded,
                   dcfs::ReadFileToString(options.tlc_output));
  ASSIGN_OR_RETURN(dcfs::TlcRun run, dcfs::ParseTlcRun(recorded));
  std::string coverage;
  if (!options.coverage.empty()) {
    ASSIGN_OR_RETURN(coverage, dcfs::ReadFileToString(options.coverage));
  }
  absl::PrintF("%s\n", run.output);
  if (std::fflush(stdout) != 0) {
    return dcfs::InternalErrorBuilder() << "cannot print TLC's output";
  }
  return dcfs::JudgeTlc(options, run, coverage);
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main() {
  absl::StatusOr<dcfs::TlcVerdict> verdict = Run();
  if (!verdict.ok()) {
    absl::FPrintF(stderr, "tlc_test: %s\n", verdict.status().ToString());
    return kNoVerdict;
  }
  absl::PrintF("%s", verdict->report);
  return verdict->passed ? 0 : kFailed;
}
