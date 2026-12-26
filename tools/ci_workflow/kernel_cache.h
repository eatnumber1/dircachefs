// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rules of the kernels' cache (row F1615).
//
// The kernel builds took about 75 of the 120 minutes of a test run, one
// after another, and every job that runs tests would build them again. One
// cache of their outputs, keyed by what the builds do, is restored by each
// job that runs tests and saved by the jobs that compute a key of their own.
#ifndef DCFS_TOOLS_CI_WORKFLOW_KERNEL_CACHE_H_
#define DCFS_TOOLS_CI_WORKFLOW_KERNEL_CACHE_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"
#include "tools/ci_workflow/workflow.h"

namespace dcfs {

// The steps that run tests, whatever their name, in the jobs that need a
// kernel's cache.
std::vector<const WorkflowStep *> TestSteps(const Workflow &workflow);

// The configs that .bazelrc defines under `test:` or `coverage:` only: a
// build cannot pass them.
absl::btree_set<std::string> TestOnlyConfigs(std::string_view bazelrc);

// What is wrong with .bazelrc's coverage options. They are the config
// `coverage_build`, which CI's kernel steps also build with (the options
// change the kernels' action keys, so the kernels it builds are the ones
// `bazel coverage` runs on), and `coverage` itself only names it.
Problems CoverageOptionProblems(std::string_view bazelrc);

// What is wrong with the kernel cache's steps in every job that runs tests.
// `targets`: the kernels that the workflow must build.
Problems KernelCacheProblems(const Workflow &workflow, std::string_view bazelrc,
                             const std::vector<std::string> &targets);

// The jobs that run //tools:ci_kernel_key in a workflow that does not set
// DCFS_KERNEL_TARGETS for all its jobs: the tool then ends with an error
// (every C++ shard of the mutation rotation's first night, run 51773312134).
std::vector<std::string> KernelKeysWithoutTargets(const Workflow &workflow);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_WORKFLOW_KERNEL_CACHE_H_
