// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The program of every apalache_test (third_party/tlaplus/apalache.bzl):
// prints what Apalache printed in the rule's action and judges it
// (tools/apalache_test_runner.h). The rule says what to expect in the
// environment. The exit code is 0 for a pass, 1 for a failure and 2 when there
// is no run to judge.
#include <cstdio>
#include <string>
#include <string_view>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "tools/apalache_test_runner.h"
#include "tools/script_test.h"
#include "tools/tlc_test_runner.h"

namespace {

constexpr int kFailed = 1;
constexpr int kNoVerdict = 2;

// Why the test fails; empty if it passes.
absl::StatusOr<std::string> Run() {
  std::string expect = dcfs::ScriptEnv("APALACHE_EXPECT");
  if (expect != "no_error" && expect != "violation") {
    return dcfs::InvalidArgumentErrorBuilder()
           << "APALACHE_EXPECT is no outcome: " << expect;
  }
  int length = 0;
  if (!absl::SimpleAtoi(dcfs::ScriptEnv("APALACHE_LENGTH"), &length)) {
    return dcfs::InvalidArgumentErrorBuilder()
           << "APALACHE_LENGTH is no number";
  }
  ASSIGN_OR_RETURN(std::string recorded,
                   dcfs::ReadFileToString(dcfs::ScriptEnv("APALACHE_OUTPUT")));
  ASSIGN_OR_RETURN(dcfs::TlcRun run, dcfs::ParseTlcRun(recorded));
  absl::PrintF("%s\n", run.output);
  return dcfs::WrongApalacheOutcome(run, length,
                                    expect == "violation"
                                        ? dcfs::ApalacheOutcome::kViolation
                                        : dcfs::ApalacheOutcome::kNoError);
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main() {
  absl::StatusOr<std::string> wrong = Run();
  if (!wrong.ok()) {
    absl::FPrintF(stderr, "apalache_test: %s\n", wrong.status().ToString());
    return kNoVerdict;
  }
  if (!wrong->empty()) {
    absl::PrintF("apalache_test: FAIL: %s\n", *wrong);
    return kFailed;
  }
  absl::PrintF("apalache_test: PASS\n");
  return 0;
}
