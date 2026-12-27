// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rules that keep CI's caches in GitHub's quota, and warm.
//
// GitHub keeps 10 GB of caches for a repository and evicts the least
// recently used. In run 50861432183 (2026-12-21) 19 disk caches a push, of
// about 1 GB each, evicted the kernels' and LLVM's caches, which every later
// run rebuilt cold.
#ifndef DCFS_TOOLS_CI_WORKFLOW_CACHE_BUDGET_H_
#define DCFS_TOOLS_CI_WORKFLOW_CACHE_BUDGET_H_

#include <cstdint>
#include <string_view>

#include "tools/ci_workflow/workflow.h"

namespace dcfs {

// The bytes that the saves of a run add to the artifacts: for each saving
// step, its job's matrix legs times its trim limit times the ratio of the
// zip to the files. `of_pushes`: the saves of a push, else those of the
// other runs. `prepare` is .github/ci/prepare.sh, which has the default
// limit.
int64_t ArtifactBytes(const Workflow &ci, std::string_view prepare,
                      bool of_pushes);

// What is over the quota, or over the declared bound of a push's artifacts.
Problems QuotaProblems(const Workflow &ci, std::string_view prepare);

// The jobs that run on every push and do not restore a cache that has a
// fixed place in the budget. A push that restores each of them before any
// save keeps it from being the least recently used.
Problems UntouchedCaches(const Workflow &ci);

// The disk-cache saves that a pull request would run, which must restore
// only.
Problems SavesOnAPullRequest(const Workflow &ci);

// The restores of the extracted LLVM that find nothing when the key changes.
// The key hashes MODULE.bazel whole, so a new dependency that LLVM does not
// use changes it (run 51916027541: 186 s to extract the same toolchain
// again). Bazel checks what it restores against the marker file, so an older
// entry is reused or fetched again, never wrong.
Problems LlvmRestoresOfOneKey(const Workflow &workflow);

// What is wrong with the repository cache. One job of ci.yml, which has
// `saves`, saves it, after it has loaded every package of the tree: a cache
// cannot be replaced, and one saved with less than the jobs load made each of
// them download the rest again (run 52156989292). The LLVM archive is dropped
// from it before the save, and no key brings the old, bigger cache back.
Problems RepositoryCacheProblems(const Workflow &workflow, bool saves);

// What is wrong with the options that `prepare` (.github/ci/prepare.sh) gives
// every Bazel: `bazel query` takes none that is for `build`, so it downloaded
// what the restored repository cache held.
Problems RepositoryOptionProblems(std::string_view prepare);

// What is wrong with the action that builds the program of that drop
// (.github/actions/llvm-archive-drop).
Problems DropActionProblems(std::string_view action);

// Whether `step` drops the LLVM archive from the repository cache.
bool DropsTheLlvmArchive(const WorkflowStep &step);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_WORKFLOW_CACHE_BUDGET_H_
