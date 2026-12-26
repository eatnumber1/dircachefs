// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Regenerates the checked-in table, refusals and conditions of a reply
// (table.txt, refusals.txt, reply_conditions.txt)
// from the rows the kernels give (`bazel run
// //tools/fuse_extract:table_regen`); each file's header, which a person edits,
// is kept. The arguments are the rows files of the kernels. table_check_test
// says when the files are stale.
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/environment.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/files.h"
#include "tools/fuse_extract/table.h"

namespace dcfs {
namespace {

// The file at `path` with its header and the rows of `kind`.
absl::Status Rewrite(const std::string &path,
                     const std::vector<std::string> &texts, RowKind kind) {
  ASSIGN_OR_RETURN(std::string old, ReadFileToString(path));
  Rebuilt rebuilt = Rebuild(old, texts, kind);
  absl::PrintF("%s", rebuilt.report);
  return WriteStringToFile(path, rebuilt.file);
}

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
  std::string directory =
      absl::StrCat(workspace->second, "/tools/fuse_extract/");
  RETURN_IF_ERROR(
      Rewrite(absl::StrCat(directory, "table.txt"), texts, RowKind::kTable));
  RETURN_IF_ERROR(Rewrite(absl::StrCat(directory, "refusals.txt"), texts,
                          RowKind::kRefusal));
  return Rewrite(absl::StrCat(directory, "reply_conditions.txt"), texts,
                 RowKind::kCondition);
}

}  // namespace
}  // namespace dcfs

int main(int argc, char **argv) {
  std::span<char *> args = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::span<char *> rest = args.subspan(1);
  absl::Status status =
      dcfs::Regenerate(std::vector<std::string>(rest.begin(), rest.end()));
  if (!status.ok()) {
    absl::FPrintF(stderr, "%v\n", status);
    return 1;
  }
  return 0;
}
