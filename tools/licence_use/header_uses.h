// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a source file uses of a header, read by Clang's preprocessor and from
// its syntax tree: the object code cannot tell, since a `static inline`
// function of the header that is inlined leaves no symbol.
#ifndef DCFS_TOOLS_LICENCE_USE_HEADER_USES_H_
#define DCFS_TOOLS_LICENCE_USE_HEADER_USES_H_

#include <memory>
#include <span>
#include <string>

#include "absl/base/nullability.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "clang/Frontend/FrontendAction.h"

namespace dcfs {

// Rows about the headers of a translation unit whose notice (notice.h) is the
// LGPL's or the GPL's. HEADER and FILE are paths as the compiler has them.
//   includes | lgpl or gpl | HEADER | FILE   FILE's unit includes the header
//   defines | HEADER | KIND | NAME           an LGPL header defines the name
//   uses | HEADER | KIND | NAME | LINES | FILE   FILE, no LGPL header, uses it
// KIND is struct (or union), enum, number (an enumerator), type, macro,
// function or other. LINES is that of the whole definition of a macro or a
// function, a function's return type and braces included, 0 for a function
// that the header only declares, and 1 for the other kinds. A member is a use
// of its structure.
using HeaderUseRows = absl::btree_set<std::string>;

// An action that adds the `includes` rows. It only preprocesses.
absl_nonnull std::unique_ptr<clang::FrontendAction> NoticedHeadersAction(
    HeaderUseRows &rows);

// An action that adds the `defines` and `uses` rows. What a used function or
// macro of the header itself uses is used by FILE too, since the compiler puts
// it into FILE's object code. `rows` outlives both actions.
absl_nonnull std::unique_ptr<clang::FrontendAction> HeaderUsesAction(
    HeaderUseRows &rows);

// Writes the rows of one source, compiled as the build does. `arguments` are
// OUTPUT, COMPILER, SOURCE and the flags. COMPILER is the build's own, by which
// Clang finds its built-in headers and its configuration file beside it. A
// source that includes no header under the LGPL is only preprocessed.
absl::Status WriteHeaderUses(std::span<const std::string> arguments);

}  // namespace dcfs

#endif  // DCFS_TOOLS_LICENCE_USE_HEADER_USES_H_
