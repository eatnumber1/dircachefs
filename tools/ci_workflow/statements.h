// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The shell of the CI workflows: a step runs one statement, since a script of
// several has no test and belongs in a program
// (docs/rules/style/cpp-over-shell.md).
#ifndef DCFS_TOOLS_CI_WORKFLOW_STATEMENTS_H_
#define DCFS_TOOLS_CI_WORKFLOW_STATEMENTS_H_

#include <string>
#include <string_view>
#include <vector>

#include "tools/ci_workflow/workflow.h"

namespace dcfs {

// Whether the `run` script `script`, as WorkflowStep holds it, is one
// statement: no second line, and no `;`, `|`, `&` or `&&` outside quotes. The
// commands of a `$( )` count.
bool IsOneStatement(std::string_view script);

// "FILE|JOB|STEP" for each of `steps`, of the file `file`, whose script is
// more than one statement, and not the two that build a program with Bazel and
// become it (ProgramRunAlone).
std::vector<std::string> StepsOfSeveralStatements(
    std::string_view file, const std::vector<WorkflowStep> &steps);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_WORKFLOW_STATEMENTS_H_
