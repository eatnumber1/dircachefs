// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The fake `tools/agents/bazel_gate.py` the self-check of the history gate
// commits into its scratch repository (tools/history_gate_test.cc): Python,
// because the gate runs it as `python3 -I tools/agents/bazel_gate.py`, and in
// a string, because the tree's Python is frozen
// (docs/rules/style/freeze-python.md).
#ifndef DCFS_TOOLS_HISTORY_GATE_FIXTURES_H_
#define DCFS_TOOLS_HISTORY_GATE_FIXTURES_H_

#include <string_view>

namespace dcfs::history_gate_fixtures {

// The fake of the tests: it logs the commit, tree, Bazel wrapper and arguments
// of each run to TREE_LOG, and exits TREE_STATUS (3: Bazel's tests failed),
// printing Bazel's summary line for the target TREE_FAIL with the verdict
// TREE_VERDICT (FAILED). Its queries answer the tagged tests and the tests
// that depend on a file (FAKE_RDEPS, FAKE_DROPPED); `info` names a
// directory and `coverage` logs its arguments to TREE_LOG.coverage.
extern const std::string_view kBazelGateOfTests;

// The fake that "builds" a tool into the checkout's output tree, as `bazel run
// --script_path` does, from the file of that name in FAKE_TOOLS.
extern const std::string_view kBazelGateOfBuilds;

}  // namespace dcfs::history_gate_fixtures

#endif  // DCFS_TOOLS_HISTORY_GATE_FIXTURES_H_
