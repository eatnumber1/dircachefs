// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_DROP_LLVM_ARCHIVE_H_
#define DCFS_TOOLS_DROP_LLVM_ARCHIVE_H_

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

// The sha256 of LLVM's release archive in `files`, the text of
// tools/sbom/toolchain_files.txt. An error unless it has exactly one.
absl::StatusOr<std::string> LlvmArchiveHash(std::string_view files);

// Removes that archive from the Bazel repository cache `cache`, if it is
// there: CI saves the cache without it (.github/workflows/ci.yml, "The
// repository cache").
absl::Status DropLlvmArchive(std::string_view files, std::string_view cache);

}  // namespace dcfs

#endif  // DCFS_TOOLS_DROP_LLVM_ARCHIVE_H_
