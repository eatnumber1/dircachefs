// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The fake `tools/bazel` the self-check of the history gate commits into its
// scratch repository (tools/history_gate_test.cc): Python, as it reads JSON and
// Bazel's own queries, and in a string, because the tree's Python is frozen
// (docs/rules/style/freeze-python.md).
#ifndef DCFS_TOOLS_HISTORY_GATE_FIXTURES_H_
#define DCFS_TOOLS_HISTORY_GATE_FIXTURES_H_

#include <string>

namespace dcfs {

// The fake of the tests: it logs the commit, tree, Bazel wrapper and arguments
// of each run to TREE_LOG, and exits TREE_STATUS (3: Bazel's tests failed),
// printing Bazel's summary line for the target TREE_FAIL with the verdict
// TREE_VERDICT (FAILED). Its queries answer the tagged tests and the tests
// that depend on a file (FAKE_RDEPS, FAKE_DROPPED); `info` names a
// directory and `coverage` logs its arguments to TREE_LOG.coverage.
// The gate finds no program at its next Bazel run once one whose arguments
// hold FAKE_VANISH_AFTER has begun.
std::string FakeBazelOfTests();

// The fake that "builds" a tool into the checkout's output tree, as `bazel run
// --script_path` does, from the file of that name in FAKE_TOOLS.
std::string FakeBazelOfBuilds();

}  // namespace dcfs

#endif  // DCFS_TOOLS_HISTORY_GATE_FIXTURES_H_
