// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which event starts which job of ci.yml, and that a set of tests that a job
// deals out is run whole.
#ifndef DCFS_TOOLS_CI_WORKFLOW_NIGHTLY_H_
#define DCFS_TOOLS_CI_WORKFLOW_NIGHTLY_H_

#include <string>
#include <string_view>
#include <vector>

#include "tools/ci_workflow/workflow.h"

namespace dcfs {

inline constexpr std::string_view kNightlyCron = "11 8 * * *";
inline constexpr std::string_view kWeeklyCron = "17 5 * * 1";

// The conditions of the jobs that wait for `kernels`: those of a push, and
// those that the merge queue ran before the push, which run at night. Each runs
// when `kernels` failed as well (it then builds the kernels it needs itself).
// With `needs:` alone it runs only after a success: run 50674309721 skipped ten
// jobs.
inline constexpr std::string_view kAfterKernelsOfAPush =
    "!cancelled() && github.event_name != 'schedule' && "
    "(needs.kernels.result == 'success' || needs.kernels.result == 'failure')";
inline constexpr std::string_view kAfterKernelsOfANight =
    "!cancelled() && github.event_name != 'push' && "
    "(needs.kernels.result == 'success' || needs.kernels.result == 'failure')";

// The names of the jobs that need `kernels`, sorted.
std::vector<std::string> JobsAfterKernels(const Workflow &workflow);

// What is wrong with the jobs that wait for the kernels' cache, and with
// those that must wait for nothing.
Problems JobOrderProblems(const Workflow &workflow);

// What is wrong with ci.yml's two schedules and the jobs of each.
Problems ScheduleProblems(const Workflow &workflow);

// What is wrong with the workflow's concurrency group. GitHub keeps one
// pending run for each group and cancels the one before it, so a group that
// a push and a schedule share lets either cancel the other: the weekly run
// of 2026-12-21 (50808140897) cancelled the pending push run for f14e7feb8.
Problems ConcurrencyProblems(const Workflow &workflow);

// What is wrong with the weekly run of the manual sibylfs_full shards, which
// hold exact pins of divergences.
Problems SibylfsProblems(const Workflow &workflow);

// What is wrong with the weekly run of the whole suite under
// ThreadSanitizer, the only run of it (row F4011).
Problems ThreadSanitizerProblems(const Workflow &workflow);

// What is wrong with the nightly run of the guest tests on each other
// kernel. Every such test is manual and tagged with its kernel, since
// development runs on 6.18 alone and CI finds what another kernel breaks
// (russ, 2026-12-22).
Problems OtherKernelsProblems(const Workflow &workflow);

// What is wrong with the run, on each push, of the small set of tests chosen
// for the other kernels.
Problems PushKernelsProblems(const Workflow &workflow);

// What is wrong with the nightly run of that set under both sanitizers, the
// only run of dcfs under them on a kernel other than 6.18.
Problems SanitizedKernelsProblems(const Workflow &workflow);

// What is wrong with the nightly run of the manual guest tests that run
// nowhere else (row F2015).
Problems ManualTestsProblems(const Workflow &workflow);

// What is wrong with the nightly run of the models that run nowhere else.
Problems ModelsProblems(const Workflow &workflow);

// What is wrong with the nightly run of the guest tests on the daemon built as
// the release is.
Problems ReleasedProblems(const Workflow &workflow);

// The jobs that deal their tests over a matrix and do not run every shard.
// A part of the tests is then run by nothing, and every job is green.
Problems ShardProblems(const Workflow &workflow);

// Whether `job` deals its tests over the shards of its matrix.
bool IsSharded(const WorkflowJob &job);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_WORKFLOW_NIGHTLY_H_
