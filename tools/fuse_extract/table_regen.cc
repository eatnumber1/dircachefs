// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Regenerates the checked-in table and refusals (table.txt, refusals.txt)
// from the rows the kernels give (`bazel run //tools/fuse_extract:table_regen`);
// each file's header, which a person edits, is kept. The arguments are the
// rows files of the kernels. table_check_test says when the files are stale.
#include <iostream>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_cat.h"
#include "dcfs/testonly/files.h"
#include "tools/environment.h"
#include "tools/fuse_extract/table.h"

namespace dcfs {
namespace {

absl::Status Regenerate(const std::vector<std::string> &rows_files) {
  ASSIGN_OR_RETURN(auto environment, ReadEnvironment());
  auto workspace = environment.find("BUILD_WORKSPACE_DIRECTORY");
  if (workspace == environment.end() || workspace->second.empty()) {
    return absl::FailedPreconditionError("run it with `bazel run`");
  }
  std::vector<std::string> texts;
  for (const std::string &path : rows_files) {
    ASSIGN_OR_RETURN(std::string text, ReadFileToString(path));
    texts.push_back(std::move(text));
  }
  for (auto [name, kind] :
       {std::pair{"table.txt", RowKind::kTable},
        std::pair{"refusals.txt", RowKind::kRefusal}}) {
    std::string path =
        absl::StrCat(workspace->second, "/tools/fuse_extract/", name);
    ASSIGN_OR_RETURN(std::string old, ReadFileToString(path));
    RETURN_IF_ERROR(WriteStringToFile(path, BuildFile(old, texts, kind)));
  }
  return absl::OkStatus();
}

}  // namespace
}  // namespace dcfs

int main(int argc, char **argv) {
  absl::Status status =
      dcfs::Regenerate(std::vector<std::string>(argv + 1, argv + argc));
  if (!status.ok()) {
    std::cerr << status << "\n";
    return 1;
  }
  return 0;
}
