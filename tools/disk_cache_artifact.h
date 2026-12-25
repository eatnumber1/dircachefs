// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which artifact of Bazel's disk cache a CI job may unpack (the action
// .github/actions/disk-cache-restore, which every job that runs Bazel uses).
// A pull request from a fork can upload an artifact of the same name, so the
// answer comes from the API's object of the artifact's workflow run, never
// from the artifact's name or contents: the run is of this repository, on
// branch main, of event push, schedule or workflow_dispatch and of ci.yml. Its
// conclusion is not asked: a cancelled run's artifact serves. The names are in
// order of preference; the newest unexpired artifact of the first name that
// has one is taken. The lookup is `gh api` (the job's GH_TOKEN, never read or
// printed); every value from the API is compared and printed as data.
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
  // The artifact names in order of preference: letters, digits, `-`, `_`.
  std::vector<std::string> names;
};

struct DiskArtifact {
  std::string id;      // the artifact's id, digits only
  std::string run_id;  // its workflow run's id, digits only
  std::string name;    // which of the requested names it has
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

// The lines the restore action appends to $GITHUB_OUTPUT for a taken artifact:
// `artifact-id=`, `run-id=` and `name=`.
std::string GithubOutput(const DiskArtifact &taken);

}  // namespace dcfs

#endif  // DCFS_TOOLS_DISK_CACHE_ARTIFACT_H_
