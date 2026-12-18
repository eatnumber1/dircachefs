// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The build-graph half of the test-weakening check (tools/graph_diff.h):
//
//   graph_diff_tool --base=FILE --tip=FILE
//
// Each file is what `bazel query --noimplicit_deps
// --output=streamed_jsonproto "filter('^//', deps(set(ROOTS)))"` printed at
// the range's base and at its tip. It prints the report the merge record
// quotes; the exit code is 0 for no finding and 3 for findings. 2 (usage, or
// a file that cannot be read) and 1 (a flag Abseil does not know) mean there
// is no verdict.
#include <string>

#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/flags/usage.h"
#include "absl/strings/str_format.h"
#include "tools/graph_diff_cli.h"

// NOLINTBEGIN(misc-use-internal-linkage): the flag objects ABSL_FLAG defines
// are looked up by name from other translation units
// (absl::FindCommandLineFlag).
ABSL_FLAG(std::string, base, "", "The graph at the range's base.");
ABSL_FLAG(std::string, tip, "", "The graph at the range's tip.");
// NOLINTEND(misc-use-internal-linkage)

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  absl::SetProgramUsageMessage(dcfs::kGraphDiffUsage);
  if (absl::ParseCommandLine(argc, argv).size() > 1) {
    absl::FPrintF(stderr, "%s", dcfs::kGraphDiffUsage);
    return dcfs::kGraphDiffNoVerdictExit;
  }
  dcfs::GraphDiffToolResult result = dcfs::RunGraphDiffTool(
      {.base = absl::GetFlag(FLAGS_base), .tip = absl::GetFlag(FLAGS_tip)});
  absl::PrintF("%s", result.out);
  absl::FPrintF(stderr, "%s", result.err);
  return result.exit_code;
}
