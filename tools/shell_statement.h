// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What may stay shell where a program cannot start by itself: one statement
// (docs/rules/style/cpp-over-shell.md).
#ifndef DCFS_TOOLS_SHELL_STATEMENT_H_
#define DCFS_TOOLS_SHELL_STATEMENT_H_

#include <string_view>

namespace dcfs {

// Whether `shell` is one statement: no newline, `;`, `|`, `&` or `&&` outside
// quotes, and no backtick outside single ones. The commands of a `$( )` count.
bool IsOneShellStatement(std::string_view shell);

}  // namespace dcfs

#endif  // DCFS_TOOLS_SHELL_STATEMENT_H_
