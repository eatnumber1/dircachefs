// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The check that the style checks reach each C++ target. The heads of the two
// lists of its exceptions say which reasons they take:
// tools/repo_shape_style_uncovered.txt, the build files without the call, and
// tools/repo_shape_style_unjudged.txt, the packages with C++ on paths that the
// test does not judge.
#ifndef DCFS_TOOLS_REPO_SHAPE_STYLE_CALL_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_STYLE_CALL_CHECKS_H_

#include <vector>

#include "tools/refusal.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

// A build file that declares C++ targets ends with style_findings_here(), which
// reads the targets above it, and //tools:style_checks_test reads what it
// finds: the package is among the args and the data of the test, and its C++ is
// on the paths that the test judges.
//
// A target is a call of a name that ends in cc_library, cc_binary or cc_test,
// or of a macro of a .bzl file that calls one, itself or through others. A rule
// that a macro calls by a variable is not seen.
std::vector<Refusal> StyleFindingsLast(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_STYLE_CALL_CHECKS_H_
