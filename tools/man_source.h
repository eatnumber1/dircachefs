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

// The page's markdown; its title has the kVersion of `version_header`, the text
// of dcfs/version.h. `titles` are headings of `manual` of level 1 to 3: one of
// level 1 has every section up to the next of level 1, any other ends at the
// next heading of level 3 or less. "Usage" gives the SYNOPSIS (its first code
// block); the others become sections in the order given, their headings in
// upper case (ASCII letters only), nested headings promoted and tables made
// into definition lists. A title `manual` lacks is an error, so that renaming a
// section breaks the build instead of dropping it from the page; so are a Usage
// with no code block, a table of over three columns and no kVersion.
absl::StatusOr<std::string> ManSource(std::string_view manual,
                                      std::string_view version_header,
                                      std::span<const std::string> titles);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MAN_SOURCE_H_
