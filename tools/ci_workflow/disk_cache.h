// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rules of CI's disk cache, which is a workflow artifact.
//
// Every hosted job died with "No space left on device" while restoring a
// disk cache of 8.30 GB (run 40418654162), so a job that saves one trims it
// first. The disk caches are artifacts since 2026-12-25: as actions/cache
// entries, they evicted the kernels' caches within 90 minutes.
#ifndef DCFS_TOOLS_CI_WORKFLOW_DISK_CACHE_H_
#define DCFS_TOOLS_CI_WORKFLOW_DISK_CACHE_H_

#include <string>
#include <string_view>
#include <vector>

#include "tools/ci_workflow/workflow.h"

namespace dcfs {

inline constexpr std::string_view kDiskCachePrefix = "bazel-disk-v2-";

// The steps that call the save action.
std::vector<const WorkflowStep *> DiskCacheSaves(const Workflow &workflow);

// The steps that call the restore action.
std::vector<const WorkflowStep *> DiskCacheRestores(const Workflow &workflow);

// Whether `step` calls the save action or an action that saves a cache.
bool SavesACache(const WorkflowStep &step);

// The steps that save a disk cache as an actions/cache entry, which none may.
std::vector<const WorkflowStep *> DiskCachesInTheQuota(
    const Workflow &workflow);

// The artifact names a workflow restores or saves a disk cache by, with "X"
// for each expression in them.
std::vector<std::string> DiskCacheNames(const Workflow &workflow);

// What is wrong with the jobs that save a disk cache: the restore that
// builds the trim program first, and the save that survives a cancel.
Problems DiskCacheJobProblems(const Workflow &workflow);

// What is wrong with the two actions: the trim before the upload, the one
// choice of the artifact, the pins and the retention.
Problems DiskCacheActionProblems(std::string_view save_action,
                                 std::string_view restore_action);

// What is wrong with the permissions of the jobs that restore or save, and
// with the steps that do. The `cold` input of ci.yml (`has_cold`) turns each
// of them off.
Problems DiskCacheRightsProblems(const Workflow &workflow, bool has_cold);

// Whether `save` keeps the results of tests and no build (`test-results-mib`).
bool KeepsTestResults(const WorkflowStep &save);

// The jobs with such a save, in order.
std::vector<std::string> TestResultJobs(const Workflow &workflow);

// What is wrong with those jobs. Each takes its builds from BuildBuddy, and in
// every tenth run of the workflow leaves its saved results be and runs every
// test: a test that fails once in many runs is found by running it again.
Problems TestResultProblems(const Workflow &workflow);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_WORKFLOW_DISK_CACHE_H_
