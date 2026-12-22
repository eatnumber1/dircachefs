// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the extractor reads besides the kernel's source: the compile command
// kbuild gave the kernel's own build of each file.
#ifndef TOOLS_FUSE_EXTRACT_INPUTS_H_
#define TOOLS_FUSE_EXTRACT_INPUTS_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

// The lines of `text` that are not blank and not `#` comments, stripped.
std::vector<std::string> ListLines(std::string_view text);

// The compiler arguments of `V=1`'s command for the file whose path ends in
// `source` in `log`: the command's words without the compiler, the
// compile-only, output and dependency-file arguments, and the source.
absl::StatusOr<std::vector<std::string>> CompileArguments(
    std::string_view log, std::string_view source);

// The sources of a kernel's fs/fuse, split into those the engine reads and
// those listed as excluded.
struct UnitSplit {
  std::vector<std::string> analysed;
  std::vector<std::string> excluded;
};

// O6, all units: every file of `present` (paths of the tree, such as
// `fs/fuse/dev.c`) has a compile command in `log` (and is analysed) or is
// listed in `excluded_lines` as `FILE | not built in this config` (and has
// none). A file that is neither, a listed file that is not in `present` or
// was built, and any other reason, fail by name.
absl::StatusOr<UnitSplit> SplitUnits(
    const std::vector<std::string> &present,
    const std::vector<std::string> &excluded_lines, std::string_view log);

}  // namespace dcfs

#endif  // TOOLS_FUSE_EXTRACT_INPUTS_H_
