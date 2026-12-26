// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The output of clang-tidy, for the tests of what reads it.
#ifndef DCFS_TOOLS_STYLE_CANNED_DIAGNOSTICS_H_
#define DCFS_TOOLS_STYLE_CANNED_DIAGNOSTICS_H_

#include <initializer_list>
#include <string>
#include <string_view>

namespace dcfs {

// The diagnostic of the custom check `custom-<check>` at `place`,
// `<file>:<line>:<column>`: its line, the source line `text` and the line with
// the caret.
std::string Diagnostic(std::string_view place, std::string_view check,
                       std::string_view message, std::string_view text);

// The function listing's diagnostics of a definition that begins at `place`,
// `<file>:<line>`, with `header`, which has the `{`.
std::string Definition(std::string_view place, std::string_view header);

// A file whose line `first` is the first of `lines`; the ones before are empty.
std::string SourceFrom(int first,
                       std::initializer_list<std::string_view> lines);

}  // namespace dcfs

#endif  // DCFS_TOOLS_STYLE_CANNED_DIAGNOSTICS_H_
