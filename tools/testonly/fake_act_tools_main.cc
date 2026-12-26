// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Stands in for each program the act launcher runs (docker, id and act itself)
// in tools/act_launcher_test.cc: no test starts a container. Prints the
// directory and the name it was started in and by, and its arguments, on
// standard error, and the value of $FAKE_OUTPUT on standard output. Fails if
// its first two words are $FAKE_FAILS
// (`docker image`).
#include <cstddef>
#include <cstdlib>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls.h"
#include "tools/script_test.h"

// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  std::span<char *absl_nonnull> words =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> command(words.begin(), words.end());
  command.front().erase(0, command.front().rfind('/') + 1);
  std::string line = absl::StrCat(absl::StrJoin(command, " "), "\n");
  absl::StatusOr<std::string> directory = dcfs::syscalls::getcwd();
  if (!directory.ok()) {
    absl::FPrintF(stderr, "getcwd: %s\n", directory.status().ToString());
    return EXIT_FAILURE;
  }
  absl::FPrintF(stderr, "RAN in %s: %s", *directory, line);
  absl::PrintF("%s", dcfs::ScriptEnv("FAKE_OUTPUT"));
  std::string fails = dcfs::ScriptEnv("FAKE_FAILS");
  return !fails.empty() && absl::StartsWith(line, fails) ? EXIT_FAILURE
                                                         : EXIT_SUCCESS;
}
