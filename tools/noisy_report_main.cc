// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Summarizes one `bazel test` of the noisy CI job (tools/noisy_report.h):
//
//   noisy_report --name=NAME --bep=FILE --testlogs=DIR --logs_out=DIR
//
// FILE is what Bazel wrote for --build_event_json_file, and the first DIR its
// testlogs directory. Prints the markdown for the job summary. The exit code is
// 0 whatever the tests did, and 2 for a usage error or a file that cannot be
// read or written.
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_format.h"
#include "absl/strings/strip.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "tools/noisy_report.h"

namespace {

constexpr int kError = 2;

absl::Status Run(const std::vector<std::string_view> &args) {
  std::string_view name;
  std::string_view bep;
  std::string_view testlogs;
  std::string_view logs_out;
  for (std::string_view arg : args) {
    if (absl::ConsumePrefix(&arg, "--name=")) {
      name = arg;
    } else if (absl::ConsumePrefix(&arg, "--bep=")) {
      bep = arg;
    } else if (absl::ConsumePrefix(&arg, "--testlogs=")) {
      testlogs = arg;
    } else if (absl::ConsumePrefix(&arg, "--logs_out=")) {
      logs_out = arg;
    } else {
      return dcfs::InvalidArgumentErrorBuilder() << "no such flag: " << arg;
    }
  }
  if (name.empty() || bep.empty() || testlogs.empty() || logs_out.empty()) {
    return dcfs::InvalidArgumentErrorBuilder()
           << "usage: noisy_report --name=NAME --bep=FILE --testlogs=DIR "
              "--logs_out=DIR";
  }
  ASSIGN_OR_RETURN(std::string events, dcfs::ReadFileToString(bep));
  ASSIGN_OR_RETURN(dcfs::NoisyTestSummaries tests,
                   dcfs::ParseNoisyTestSummaries(events));
  if (absl::PrintF("%s", dcfs::NoisyReport(name, tests)) < 0 ||
      std::fflush(stdout) != 0) {
    return dcfs::InternalErrorBuilder() << "writing the report failed";
  }
  return dcfs::CopyNoisyLogs(tests, testlogs, logs_out);
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *absl_nonnull> argv_span =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  absl::Status status = Run({argv_span.begin() + 1, argv_span.end()});
  if (!status.ok()) {
    absl::FPrintF(stderr, "noisy_report: %s\n", status.ToString());
    return kError;
  }
  return 0;
}
