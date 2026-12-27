// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The steps of tools/mutation/workflow_steps.h, as a program:
//   bazel run //tools/mutation:workflow_steps -- plan-shards
//       --mutants=FILE --problems=FILE --per_shard=N
//   GH_TOKEN=... bazel run //tools/mutation:workflow_steps -- earlier-groups
//       --group=G --groups_dir=DIRECTORY
// Standard output is for $GITHUB_OUTPUT, standard error for the log. A relative
// path is of the directory where `bazel run` was called. The repository and the
// run are GITHUB_REPOSITORY and GITHUB_RUN_ID; `gh` reads the token from the
// environment, which this never touches.
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/environment.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "tools/mutation/workflow_steps.h"
#include "weakens/process_runner.h"

// NOLINTBEGIN(misc-use-internal-linkage): a flag has external linkage
// (absl::FindCommandLineFlag).
ABSL_FLAG(std::string, mutants, "", "What mutate generate --out wrote.");
ABSL_FLAG(std::string, problems, "", "What its --problems_out wrote.");
ABSL_FLAG(int, per_shard, 0, "The most mutants of one shard.");
ABSL_FLAG(std::string, summary_out, "", "Where the summary goes too.");
ABSL_FLAG(int, group, 0, "The group that this run judges.");
ABSL_FLAG(std::string, groups_dir, "",
          "Where the earlier results go, as G/group.json.");
// NOLINTEND(misc-use-internal-linkage)

namespace {

absl::StatusOr<dcfs::StepResult> Run(std::string_view command) {
  ASSIGN_OR_RETURN(auto environment, dcfs::ReadEnvironment());
  auto path_of = [&](const std::string &path) {
    std::string directory = environment["BUILD_WORKING_DIRECTORY"];
    if (path.starts_with('/') || directory.empty()) return path;
    return absl::StrCat(directory, "/", path);
  };
  if (command == "plan-shards") {
    ASSIGN_OR_RETURN(
        std::string mutants,
        dcfs::ReadFileToString(path_of(absl::GetFlag(FLAGS_mutants))));
    ASSIGN_OR_RETURN(
        std::string problems,
        dcfs::ReadFileToString(path_of(absl::GetFlag(FLAGS_problems))));
    ASSIGN_OR_RETURN(
        dcfs::StepResult plan,
        dcfs::PlanShards(mutants, problems, absl::GetFlag(FLAGS_per_shard)));
    if (std::string out = absl::GetFlag(FLAGS_summary_out); !out.empty()) {
      RETURN_IF_ERROR(dcfs::WriteStringToFile(path_of(out), plan.summary));
    }
    return plan;
  }
  if (command == "earlier-groups") {
    if (absl::GetFlag(FLAGS_groups_dir).empty()) {
      return dcfs::InvalidArgumentErrorBuilder() << "needs --groups_dir";
    }
    dcfs::ProcessRunner runner(environment["PATH"]);
    return dcfs::FetchEarlierGroups(
        {.repository = environment["GITHUB_REPOSITORY"],
         .run_id = environment["GITHUB_RUN_ID"],
         .group = absl::GetFlag(FLAGS_group),
         .directory = path_of(absl::GetFlag(FLAGS_groups_dir))},
        runner);
  }
  return dcfs::InvalidArgumentErrorBuilder()
         << "needs a command: plan-shards or earlier-groups";
}

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  std::vector<std::string_view> words;
  for (std::string_view word : absl::ParseCommandLine(argc, argv)) {
    words.push_back(word);
  }
  absl::StatusOr<dcfs::StepResult> result =
      Run(words.size() == 2 ? words.back() : "");
  if (!result.ok()) {
    absl::FPrintF(stderr, "workflow_steps: %s\n", result.status().ToString());
    return 1;
  }
  absl::FPrintF(stderr, "%s", result->summary);
  absl::PrintF("%s", result->output);
  return 0;
}
