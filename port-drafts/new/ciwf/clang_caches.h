// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rules of the two caches of builds of Clang's libraries, each of which
// one job owns.
#ifndef DCFS_TOOLS_CI_WORKFLOW_CLANG_CACHES_H_
#define DCFS_TOOLS_CI_WORKFLOW_CLANG_CACHES_H_

#include "tools/ci_workflow/workflow.h"

namespace dcfs {

// What is wrong with the job `static-analyzer`. The analyzer's library is
// 3,914 actions (42 minutes on the remote executors): the targets that need
// it carry a tag, no other job builds or tests them, and this one has a
// cache for them.
Problems AnalyzerProblems(const Workflow &ci);

// What is wrong with the cache of the job `coverage` for Clang's libraries
// in the coverage configuration (4,363 actions). A step of its own builds
// them with a disk cache of its own, so that the outputs stay in the output
// base and `bazel coverage` finds them up to date: its options must be
// coverage's.
Problems CoverageClangProblems(const Workflow &ci);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_WORKFLOW_CLANG_CACHES_H_
