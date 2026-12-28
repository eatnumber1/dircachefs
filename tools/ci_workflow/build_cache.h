// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rules of the jobs that take from BuildBuddy what the presubmit built
// there, so that no runner builds it again.
#ifndef DCFS_TOOLS_CI_WORKFLOW_BUILD_CACHE_H_
#define DCFS_TOOLS_CI_WORKFLOW_BUILD_CACHE_H_

#include <string>
#include <string_view>
#include <vector>

#include "tools/ci_workflow/workflow.h"

namespace dcfs {

// The jobs with a step that takes builds from BuildBuddy, in order.
std::vector<std::string> JobsThatTakeBuilds(const Workflow &workflow);

// Those of them whose test driver may have BuildBuddy run actions, in order.
std::vector<std::string> JobsWithExecutors(const Workflow &workflow);

// What is wrong with those steps. A job that has no key, or that BuildBuddy
// does not answer, must build everything itself, and a `cold` run must.
Problems TakeBuildsProblems(const Workflow &workflow);

// What is wrong with .bazelrc: an action must have one key here and on
// BuildBuddy, in a disk cache too.
Problems SharedCacheProblems(std::string_view bazelrc);

// What is wrong with .bazelrc: a job must download only what runs in it. Every
// file between a source and a test filled the runner's disk (run 52121254806).
Problems DownloadProblems(std::string_view bazelrc);

// What is wrong with .bazelrc: without BuildBuddy a job must build everything
// itself. An outage would fail every job that takes builds.
Problems OutageProblems(std::string_view bazelrc);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_WORKFLOW_BUILD_CACHE_H_
