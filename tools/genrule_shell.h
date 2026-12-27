// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The shell of the Bazel rules: a genrule runs one statement, and no rule of
// ours runs a script by run_shell. A script of several statements has no test
// and belongs in a program (docs/rules/style/cpp-over-shell.md).
#ifndef DCFS_TOOLS_GENRULE_SHELL_H_
#define DCFS_TOOLS_GENRULE_SHELL_H_

#include <string>
#include <string_view>

#include "absl/container/btree_set.h"

namespace dcfs {

// The genrules of `graph`, the XML of `bazel query --output=xml`, whose command
// (cmd, or cmd_bash, which Bazel prefers) is more than one statement:
// "PACKAGE|MACRO" for all that one macro makes in a package, else the rule's
// label.
absl::btree_set<std::string> GenrulesOfSeveralStatements(
    std::string_view graph);

// How often the Starlark text `bzl` calls run_shell.
int RunShellCalls(std::string_view bzl);

}  // namespace dcfs

#endif  // DCFS_TOOLS_GENRULE_SHELL_H_
