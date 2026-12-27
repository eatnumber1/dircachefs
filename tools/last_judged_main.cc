// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The commit a CI step judges from (tools/last_judged.h), as a line for
// $GITHUB_OUTPUT: `base=<sha>`; the note of where it came from goes to
// standard error.
//   GH_TOKEN=... python3 -I tools/agents/bazel_gate.py bazel run
//       //tools:last_judged -- --branch=main --marker=NAME --head=SHA
//       [--fallback=SHA] [--submits] >>"$GITHUB_OUTPUT"
// `gh` reads the token from the job's environment; this never touches it.
// The checkout is BUILD_WORKSPACE_DIRECTORY (`bazel run` sets it), the
// repository GITHUB_REPOSITORY.
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "bedrock/environment.h"
#include "bedrock/span_of.h"
#include "tools/last_judged.h"
#include "tools/process_runner.h"

namespace {

// The value of `--name=value` among `args`, or empty.
std::string Flag(const std::vector<std::string_view> &args,
                 std::string_view name) {
  std::string prefix = absl::StrFormat("--%s=", name);
  for (std::string_view arg : args) {
    if (absl::StartsWith(arg, prefix)) {
      return std::string(arg.substr(prefix.size()));
    }
  }
  return "";
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string_view> args(argv_span.begin() + 1, argv_span.end());
  auto environment = dcfs::ReadEnvironment();
  if (!environment.ok()) {
    absl::FPrintF(stderr, "last_judged: %s\n", environment.status().ToString());
    return 1;
  }
  dcfs::LastJudgedRequest request = {
      .repository = (*environment)["GITHUB_REPOSITORY"],
      .branch = Flag(args, "branch"),
      .marker = Flag(args, "marker"),
      .head = Flag(args, "head"),
      .fallback = Flag(args, "fallback"),
      .workspace = (*environment)["BUILD_WORKSPACE_DIRECTORY"]};
  dcfs::ProcessRunner runner((*environment)["PATH"]);
  absl::StatusOr<dcfs::LastJudged> found =
      dcfs::FindLastJudged(request, runner);
  if (!found.ok()) {
    absl::FPrintF(stderr, "last_judged: %s\n", found.status().ToString());
    return 1;
  }
  absl::FPrintF(stderr, "last_judged: %s: %s\n", found->base, found->how);
  absl::FPrintF(stdout, "base=%s\n", found->base);
  // Also `submits=<sha> <sha> ...`, the tip of each submit since the base,
  // oldest first.
  if (absl::c_linear_search(args, "--submits")) {
    dcfs::Submits submits = dcfs::SubmitsSince(request, found->base, runner);
    absl::FPrintF(stderr, "last_judged: %s\n", submits.how);
    absl::FPrintF(stdout, "submits=%s\n", absl::StrJoin(submits.tips, " "));
  }
  return 0;
}
