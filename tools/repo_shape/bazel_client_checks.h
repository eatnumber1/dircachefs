// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The check that every client of Bazel goes through the gate.
#ifndef DCFS_TOOLS_REPO_SHAPE_BAZEL_CLIENT_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_BAZEL_CLIENT_CHECKS_H_

#include <vector>

#include "tools/refusal.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

// A script, a workflow or a program below tools, .github, test and bench runs
// Bazel through tools/agents/bazel_gate.py, or has a row with a reason in
// tools/repo_shape_bazel_clients.txt. A call is the program at the start of a
// command of shell, or as the first of a list of arguments in Python and C++,
// written out or by a name that has `bazel` in it. A program behind another
// name is not seen, and the `bazel` of a test is a stand-in.
std::vector<Refusal> BazelThroughTheGate(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_BAZEL_CLIENT_CHECKS_H_
