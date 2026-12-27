// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Regenerates fusewire/testonly/observed_shapes.txt from the logs of the three
// guest targets (fusewire/testonly/observed.h: kRegenerateCommand); the table's
// header is kept. What guards the table is not this tool but the guest check,
// which compares each kernel's live requests with its block exactly in every
// presubmit run: a table made from a stale, filtered or failed log fails the
// presubmit. The tool's refusals (RegeneratedTable) are a convenience; it does
// not look at a log's age.
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/testonly/files.h"
#include "fusewire/testonly/observed.h"
#include "test/qemu/environment_of_this_process.h"

namespace dcfs {
namespace {

constexpr std::string_view kTargets[] = {
    "kernel_facts_fuse_requests_test", "kernel_facts_fuse_requests_test_6_12",
    "kernel_facts_fuse_requests_test_latest"};
constexpr std::string_view kTable = "fusewire/testonly/observed_shapes.txt";

absl::Status Regenerate() {
  ASSIGN_OR_RETURN(std::string workspace,
                   EnvironmentValueOfThisProcess("BUILD_WORKSPACE_DIRECTORY"));
  if (workspace.empty()) {
    return absl::FailedPreconditionError("run it with `bazel run`");
  }
  std::vector<std::string> logs;
  for (std::string_view target : kTargets) {
    ASSIGN_OR_RETURN(
        std::string log,
        ReadFileToString(absl::StrCat(workspace, "/bazel-testlogs/test/qemu/",
                                      target, "/test.log")));
    logs.push_back(std::move(log));
  }
  std::string path = absl::StrCat(workspace, "/", kTable);
  ASSIGN_OR_RETURN(std::string old, ReadFileToString(path));
  ASSIGN_OR_RETURN(std::string table, RegeneratedTable(logs, old));
  return WriteStringToFile(path, table);
}

}  // namespace
}  // namespace dcfs

int main() {
  absl::Status status = dcfs::Regenerate();
  if (!status.ok()) {
    absl::FPrintF(stderr, "%v\n", status);
    return 1;
  }
  return 0;
}
