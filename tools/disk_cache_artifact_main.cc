// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The disk-cache artifact a CI job may unpack (tools/disk_cache_artifact.h),
// as `artifact-id=`, `run-id=` and `name=` lines on standard output, or
// nothing; the notes and reasons go to standard error. The exit code is 0
// whatever the answer: a cache that cannot be found is no reason to fail a job.
//   GH_TOKEN=... DCFS_DISK_ARTIFACTS="NAME NAME" python3 -I \
//       tools/agents/bazel_gate.py bazel run //tools:disk_cache_artifact
// `gh` reads the token from the job's environment; this never touches it. The
// repository is GITHUB_REPOSITORY, the artifact names DCFS_DISK_ARTIFACTS,
// separated by spaces, in order of preference, and the run's ref GITHUB_REF.
#include <string>

#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/environment.h"
#include "tools/disk_cache_artifact.h"
#include "tools/process_runner.h"

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main() {
  auto environment = dcfs::ReadEnvironment();
  if (!environment.ok()) {
    absl::FPrintF(stderr, "disk_cache_artifact: not restoring: %s\n",
                  environment.status().ToString());
    return 0;
  }
  dcfs::DiskArtifactRequest request = {
      .repository = (*environment)["GITHUB_REPOSITORY"],
      .names = absl::StrSplit((*environment)["DCFS_DISK_ARTIFACTS"],
                              absl::ByAnyChar(" \t\n"), absl::SkipEmpty()),
      .ref = (*environment)["GITHUB_REF"]};
  dcfs::ProcessRunner runner((*environment)["PATH"]);
  absl::StatusOr<dcfs::DiskArtifactChoice> choice =
      dcfs::ChooseDiskArtifact(request, runner);
  if (!choice.ok()) {
    absl::FPrintF(stderr, "disk_cache_artifact: not restoring: %s\n",
                  choice.status().ToString());
    return 0;
  }
  for (const std::string &note : choice->notes) {
    absl::FPrintF(stderr, "disk_cache_artifact: %s\n", note);
  }
  if (!choice->taken.has_value()) {
    absl::FPrintF(stderr, "disk_cache_artifact: none usable\n");
    return 0;
  }
  absl::FPrintF(stderr, "disk_cache_artifact: taking %s of run %s\n",
                choice->taken->id, choice->taken->run_id);
  absl::FPrintF(stdout, "%s", dcfs::GithubOutput(*choice->taken));
  return 0;
}
