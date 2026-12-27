// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The files of a checkout, as git lists them.
#ifndef DCFS_TOOLS_REPO_SHAPE_GIT_FILES_H_
#define DCFS_TOOLS_REPO_SHAPE_GIT_FILES_H_

#include <string_view>

#include "absl/status/statusor.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

// Reads the files of the checkout at `root` that git tracks, and those that it
// does not track yet and does not ignore.
//
// Which of them are binary is git's own judgement, "the file content
// identification used by Git" (git-ls-files(1), `--eol`): a NUL, a lone CR or
// control bytes. An empty file and a symbolic link are not.
absl::StatusOr<SourceTree> ReadCheckout(std::string_view root);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_GIT_FILES_H_
