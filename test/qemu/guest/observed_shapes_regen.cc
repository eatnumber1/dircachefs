// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Regenerates guest/observed_shapes.txt from what the three pinned kernels
// sent: the blocks that kernel_facts_fuse_requests_test (and its _6_12 and
// _latest variants) printed in their logs. Run by `bazel run`, in the
// workspace, after those tests ran (guest/observed.h: kRegenerateCommand).
// Only the blocks change: the table's header is kept.
#include <iostream>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/testonly/files.h"
#include "test/qemu/environment_of_this_process.h"
#include "test/qemu/guest/observed.h"

namespace dcfs {
namespace {

constexpr std::string_view kTargets[] = {
    "kernel_facts_fuse_requests_test", "kernel_facts_fuse_requests_test_6_12",
    "kernel_facts_fuse_requests_test_latest"};
constexpr std::string_view kTable = "test/qemu/guest/observed_shapes.txt";

// The table's own `#` lines, up to its first line that is not one.
std::string HeaderOf(std::string_view table) {
  std::string header;
  for (std::string_view line : absl::StrSplit(table, '\n')) {
    if (line.empty() || line.front() != '#') break;
    absl::StrAppend(&header, line, "\n");
  }
  return header;
}

absl::Status Regenerate() {
  ASSIGN_OR_RETURN(std::string workspace,
                   EnvironmentValueOfThisProcess("BUILD_WORKSPACE_DIRECTORY"));
  if (workspace.empty()) {
    return absl::FailedPreconditionError("run it with `bazel run`");
  }
  ShapeTable table;
  for (std::string_view target : kTargets) {
    ASSIGN_OR_RETURN(
        std::string log,
        ReadFileToString(absl::StrCat(workspace, "/bazel-testlogs/test/qemu/",
                                      target, "/test.log")));
    ASSIGN_OR_RETURN(ShapeTable blocks, ExtractBlocks(log));
    for (auto &[release, keys] : blocks) table[release] = std::move(keys);
  }
  std::string missing = MissingReleases(table);
  if (!missing.empty()) {
    return absl::NotFoundError(
        absl::StrCat("the logs have no block for the pinned kernels: ", missing,
                     "; a kernel was bumped, so kPinnedReleases in "
                     "guest/observed.h comes first"));
  }
  ASSIGN_OR_RETURN(std::string old,
                   ReadFileToString(absl::StrCat(workspace, "/", kTable)));
  return WriteStringToFile(absl::StrCat(workspace, "/", kTable),
                           RenderTable(HeaderOf(old), table));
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
