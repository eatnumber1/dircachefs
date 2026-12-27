// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checks of how our Starlark refuses: a package's refusals.bzl has a
// function X_refusal for each way to misuse its macros, which returns None or
// `refusal(WHAT, FIX, RULE)`, and the macro passes that to fail(). A package is
// in kPackages of refusal_checks.cc once each of its fail() calls is a refusal
// that a person acts on.
#ifndef DCFS_TOOLS_REPO_SHAPE_REFUSAL_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_REFUSAL_CHECKS_H_

#include <vector>

#include "groundrules/refusal.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

// Each return of a function X_refusal in a refusals.bzl is None or a call of
// refusal(), whose rule is a string literal that names a file of the tree: a
// .md file, `FILE.md#ANCHOR`, `FILE.md, "HEADING"` or `FILE.bzl, "MACRO: ARG"`,
// for an argument that the docstring of MACRO documents.
std::vector<Refusal> RefusalClause(const SourceTree &tree);

// In the .bzl files of those packages, fail() takes one call of an X_refusal
// that the file loads by its own name, or a variable that only such calls set.
// Only refusal() of test/qemu/refusals.bzl fails with anything else. A failure
// through a macro or a rule is not seen, nor whether an `if` guards the call.
std::vector<Refusal> FailTakesRefusals(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_REFUSAL_CHECKS_H_
