// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Stands in for `java` in the tests of the programs that run it
// (tools/tlc_test_runner_test.cc, tools/java_tool_test.cc): prints how it was
// started, then $FAKE_JAVA_OUTPUT, and exits with $FAKE_JAVA_STATUS. With
// $FAKE_JAVA_WAITS, the path of a FIFO, it first reads that to its end; with
// $FAKE_JAVA_SIGNAL, a signal's number, it dies of that.
#include <csignal>
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "tools/script_test.h"

namespace {

// The status to exit with, for the arguments `args`.
absl::StatusOr<int> Run(std::span<const std::string> args) {
  ASSIGN_OR_RETURN(std::vector<std::string> names, dcfs::ListDirectory("."));
  absl::PrintF("ARGS: %s\n", absl::StrJoin(args, " "));
  absl::PrintF("TMPDIR: %s\n", dcfs::ScriptEnv("TMPDIR"));
  absl::PrintF("FILES: %s\n", absl::StrJoin(names, " "));
  absl::PrintF("%s\n", dcfs::ScriptEnv("FAKE_JAVA_OUTPUT"));
  if (std::fflush(stdout) != 0) {
    return dcfs::InternalErrorBuilder() << "cannot print";
  }
  absl::FPrintF(stderr, "%s", dcfs::ScriptEnv("FAKE_JAVA_ERROR"));
  if (std::string fifo = dcfs::ScriptEnv("FAKE_JAVA_WAITS"); !fifo.empty()) {
    RETURN_IF_ERROR(dcfs::ReadFileToString(fifo).status());
  }
  int signal = 0;
  if (absl::SimpleAtoi(dcfs::ScriptEnv("FAKE_JAVA_SIGNAL"), &signal) &&
      std::raise(signal) != 0) {
    return dcfs::InternalErrorBuilder() << "cannot raise " << signal;
  }
  int status = 0;
  if (std::string wanted = dcfs::ScriptEnv("FAKE_JAVA_STATUS");
      !wanted.empty() && !absl::SimpleAtoi(wanted, &status)) {
    return dcfs::InvalidArgumentErrorBuilder() << "no status: " << wanted;
  }
  return status;
}

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // No test expects this status.
  constexpr int kBroken = 99;
  std::span<char *absl_nonnull> words =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> args(words.begin() + 1, words.end());
  absl::StatusOr<int> status = Run(args);
  if (!status.ok()) {
    absl::FPrintF(stderr, "fake_java: %s\n", status.status().ToString());
    return kBroken;
  }
  return *status;
}
