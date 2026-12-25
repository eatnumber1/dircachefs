// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which artifact of Bazel's disk cache a CI job may unpack (the pilot of
// `manual-nightly (plain)`, .github/workflows/ci.yml). The repository is
// public and a pull request from a fork can upload an artifact of the same
// name, so the answer is decided from the API's object of the artifact's
// workflow run, never from the artifact's name or contents: the run is of
// this repository (head_repository), on branch main, of event push, schedule
// or workflow_dispatch, and of the workflow file ci.yml. The newest such
// artifact that has not expired is taken. The lookup is `gh api` (the job's
// GH_TOKEN, which this never reads or prints); every value from the API is
// compared and printed as data, never run.
#ifndef DCFS_TOOLS_DISK_CACHE_ARTIFACT_H_
#define DCFS_TOOLS_DISK_CACHE_ARTIFACT_H_

#include <optional>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "tools/command_runner.h"

namespace dcfs {

struct DiskArtifactRequest {
  std::string repository;  // OWNER/NAME, as GITHUB_REPOSITORY
  std::string name;        // the artifact's name: letters, digits, `-`, `_`
};

struct DiskArtifact {
  std::string id;      // the artifact's id, digits only
  std::string run_id;  // its workflow run's id, digits only
};

struct DiskArtifactChoice {
  std::optional<DiskArtifact> taken;  // none when no artifact is usable
  std::vector<std::string> notes;     // one line for each one passed over
};

// The artifact to unpack, or why there is none. An error (gh cannot run or
// answers badly) is the caller's to turn into "go on without"; it is never an
// artifact of a run that was not looked at.
absl::StatusOr<DiskArtifactChoice> ChooseDiskArtifact(
    const DiskArtifactRequest &request, CommandRunner &runner);

}  // namespace dcfs

#endif  // DCFS_TOOLS_DISK_CACHE_ARTIFACT_H_
