// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which artifact of Bazel's disk cache a CI job may unpack
// (.github/actions/disk-cache-restore). A fork's pull request can upload one of
// the same name, so the API's object of its workflow run decides, never its
// name or contents: a run of this repository, on main, of event push, schedule
// or workflow_dispatch and of ci.yml, whatever its conclusion. A run of a
// branch release-X takes that branch's own first; no other run takes them. The
// newest unexpired one of the first name that has one is taken. `gh api` asks
// with the job's GH_TOKEN, never read or printed, and every answer is data.
#ifndef DCFS_TOOLS_DISK_CACHE_ARTIFACT_H_
#define DCFS_TOOLS_DISK_CACHE_ARTIFACT_H_

#include <optional>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "weakens/command_runner.h"

namespace dcfs {

struct DiskArtifactRequest {
  std::string repository;  // OWNER/NAME, as GITHUB_REPOSITORY
  // The artifact names in order of preference: letters, digits, `-`, `_`.
  std::vector<std::string> names;
  std::string ref = {};  // of the asking run, as GITHUB_REF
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
