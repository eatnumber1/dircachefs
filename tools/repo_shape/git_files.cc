// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/git_files.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_split.h"
#include "bedrock/subprocess.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

absl::StatusOr<SourceTree> ReadCheckout(std::string_view root) {
  std::vector<std::string> argv = {"git",      "ls-files", "-z",
                                   "--cached", "--others", "--exclude-standard",
                                   "--eol"};
  ASSIGN_OR_RETURN(
      ProgramRun git,
      RunProgram("/usr/bin/git", argv, Capture::kStdout, {.directory = root}));
  if (git.wait_status != 0) {
    return absl::StatusBuilder(absl::StatusCode::kInternal)
           << "git ls-files failed in " << root << ": " << git.wait_status;
  }
  std::vector<std::string> paths;
  absl::btree_set<std::string> binaries;
  // Each is `i/<of the index> w/<of the file> attr/<attributes>`, a tab and
  // the path.
  for (std::string_view entry :
       absl::StrSplit(git.output, '\0', absl::SkipEmpty())) {
    std::pair<std::string_view, std::string_view> fields =
        absl::StrSplit(entry, absl::MaxSplits('\t', 1));
    auto [kinds, path] = fields;
    paths.emplace_back(path);
    if (absl::StrContains(kinds, "i/-text") ||
        absl::StrContains(kinds, "w/-text")) {
      binaries.emplace(path);
    }
  }
  ASSIGN_OR_RETURN(SourceTree tree, ReadSourceTree(root, paths));
  return SourceTree(tree.files(), std::move(binaries));
}

}  // namespace dcfs
