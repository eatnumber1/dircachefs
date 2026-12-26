// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rules of the mutation rotation, .github/workflows/mutation.yml.
//
// russ, 2026-12-24: "no random sampling. The tests must be deterministic.
// ... you can partition it into 7 groups that run on each night in the
// week". Every night runs group K of seven, K the UTC weekday of the run's
// created_at.
#ifndef DCFS_TOOLS_CI_WORKFLOW_ROTATION_H_
#define DCFS_TOOLS_CI_WORKFLOW_ROTATION_H_

#include "tools/ci_workflow/workflow.h"

namespace dcfs {

// What is wrong with the rotation. Its shards restore the disk cache of each
// presubmit shard of `ci`, which is ci.yml.
Problems RotationProblems(const Workflow &rotation, const Workflow &ci);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_WORKFLOW_ROTATION_H_
