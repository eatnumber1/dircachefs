// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Regenerates guest/observed_shapes.txt from what the three pinned kernels
// sent: the blocks that kernel_facts_fuse_requests_test (and its _6_12 and
// _latest variants) printed in their logs. Run by `bazel run`, in the
// workspace, after those tests ran (guest/observed.h: kRegenerateCommand).
// Only the blocks change: the table's header is kept.
//
// What guards the table is not this tool: the guest check compares each
// pinned kernel's live requests with its block exactly in every gate run,
// so a table made from a stale, filtered or failed log fails the gate. The
// tool's refusals (RegeneratedTable) are a convenience, and it does not look
// at how old a log is.
#include <iostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_cat.h"
#include "dcfs/testonly/files.h"
#include "test/qemu/environment_of_this_process.h"
#include "test/qemu/guest/observed.h"

namespace dcfs {
namespace {

constexpr std::string_view kTargets[] = {
    "kernel_facts_fuse_requests_test", "kernel_facts_fuse_requests_test_6_12",
    "kernel_facts_fuse_requests_test_latest"};
constexpr std::string_view kTable = "test/qemu/guest/observed_shapes.txt";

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
    std::cerr << status << "\n";
    return 1;
  }
  return 0;
}
