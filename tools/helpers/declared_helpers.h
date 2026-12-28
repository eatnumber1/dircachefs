// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The helpers that a header declares, as Clang parses it.
#ifndef DCFS_TOOLS_HELPERS_DECLARED_HELPERS_H_
#define DCFS_TOOLS_HELPERS_DECLARED_HELPERS_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "tools/helpers/helper.h"

namespace dcfs {

// The functions, types and macros that others may use of the header `command`
// parses (ReadParsedSource, tools/dedup/parsed_source.h), in the order of their
// lines. `header` and `target` are what each helper gets for its own.
//
// Left out are what is private, protected, deleted or in a namespace that is
// internal by its name or by having none; what repeats a declaration (an
// override, a specialization, a definition of what is declared above it); and
// constructors, destructors and operators, which come with their class.
absl::StatusOr<std::vector<Helper>> DeclaredHelpers(
    std::string_view header, std::string_view target,
    std::vector<std::string> command);

}  // namespace dcfs

#endif  // DCFS_TOOLS_HELPERS_DECLARED_HELPERS_H_
