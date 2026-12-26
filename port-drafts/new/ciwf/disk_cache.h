// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rules of CI's disk cache, which is a workflow artifact.
//
// Every hosted job died with "No space left on device" while restoring a
// disk cache of 8.30 GB (run 40418654162): the archive and its tree are on
// the disk at once, and Bazel's own limit acts only while its server idles.
// So a job that saves a disk cache trims it first. Since 2026-12-25 the disk
// caches are artifacts, not actions/cache entries: GitHub keeps 10 GB of
// caches for a repository, and the 5 GB a push saved evicted the kernel
// caches within 90 minutes.
//
// Two composite actions hold the one implementation of the restore and of
// the save (.github/actions/disk-cache-restore, disk-cache-save). What is
// held here:
//
//   * the save action trims, and uploads only after a trim that succeeded;
//   * a cancelled or timed-out job still saves, and nothing in the save asks
//     whether the run passed;
//   * every artifact name has one versioned prefix, so that a cache that
//     grew too big is abandoned by a new version;
//   * the only permission beyond `contents: read` is `actions: read`, and
//     //tools:disk_cache_artifact alone chooses the artifact.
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

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_WORKFLOW_DISK_CACHE_H_
