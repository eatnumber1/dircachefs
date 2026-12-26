// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The markdown source of the dcfs(8) man page, taken from the text of
// docs/manual.md and docs/limitations.md, which pandoc turns into the page
// (man/BUILD.bazel).
#ifndef DCFS_TOOLS_MAN_SOURCE_H_
#define DCFS_TOOLS_MAN_SOURCE_H_

#include <span>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs {

// The page's markdown. `version_header` is the text of dcfs/version.h, whose
// kVersion the title carries. Each of `titles` is the title of a heading of
// `manual` of level 1 to 3. "Usage" supplies the SYNOPSIS (its first code
// block); the others become sections of the page in the order given, the
// heading in upper case (ASCII letters only), nested headings promoted with it
// and tables turned into definition lists. A title it lacks is an
// error, so that renaming a section breaks the build instead of dropping it
// from the page; so are a Usage with no code block, a table with more than
// three columns and a header with no kVersion.
absl::StatusOr<std::string> ManSource(std::string_view manual,
                                      std::string_view version_header,
                                      std::span<const std::string> titles);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MAN_SOURCE_H_
