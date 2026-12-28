// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/trace_record.h"

// WIFEXITED, WEXITSTATUS and WTERMSIG: misc-include-cleaner
// attributes the POSIX macros to this C header (docs/style.md, "A POSIX
// macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/files.h"

namespace dcfs {
namespace {

// How many lines of the guest's output a failed run shows.
// chosen: the 200 the shell version showed (tail -n 200).
constexpr size_t kGuestTailLines = 200;

}  // namespace

int ShellExitStatus(int wait_status) {
  // A shell reports a signal's death as 128 plus its number.
  constexpr int kSignalBase = 128;
  return WIFEXITED(wait_status) ? WEXITSTATUS(wait_status)
                                : kSignalBase + WTERMSIG(wait_status);
}

std::string GuestFailure(std::string_view output, int wait_status) {
  std::vector<std::string_view> lines = absl::StrSplit(output, '\n');
  // StrSplit gives at least one piece; the last is empty after a final newline.
  if (lines.back().empty()) lines.pop_back();
  size_t from =
      lines.size() > kGuestTailLines ? lines.size() - kGuestTailLines : 0;
  std::string out;
  for (size_t i = from; i < lines.size(); ++i) {
    absl::StrAppend(&out, lines[i], "\n");
  }
  absl::StrAppend(&out, kTraceValidateName,
                  "FAIL: the guest run failed (exit status ",
                  ShellExitStatus(wait_status), ")\n");
  return out;
}

absl::StatusOr<GuestRun> RunGuest(const std::vector<std::string> &argv,
                                  bool uml, const std::string &temporary,
                                  const std::string &outputs) {
  std::vector<std::pair<std::string, std::string>> environment = {
      {"TEST_TMPDIR", temporary}, {"TEST_UNDECLARED_OUTPUTS_DIR", outputs}};
  ASSIGN_OR_RETURN(ProgramRun run, RunProgram(argv[0], argv, Capture::kOutput,
                                              {.environment = environment}));
  if (run.wait_status != 0) {
    return GuestRun{.failure = GuestFailure(run.output, run.wait_status),
                    .serial = ""};
  }
  std::string log = absl::StrCat(outputs, "/serial.log");
  if (uml) {
    RETURN_IF_ERROR(WriteStringToFile(log, run.output));
    return GuestRun{.failure = "", .serial = std::move(run.output)};
  }
  ASSIGN_OR_RETURN(std::string serial, ReadFileToString(log));
  return GuestRun{.failure = "", .serial = std::move(serial)};
}

}  // namespace dcfs
