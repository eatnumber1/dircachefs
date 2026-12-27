// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What two steps of the mutation workflows (.github/workflows/mutation.yml and
// mutation-drop-branch-backfill.yml) work out between two runs of mutate.
#ifndef DCFS_TOOLS_MUTATION_WORKFLOW_STEPS_H_
#define DCFS_TOOLS_MUTATION_WORKFLOW_STEPS_H_

#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "weakens/command_runner.h"

namespace dcfs {

// What a step gives to the later ones and to the reader.
struct StepResult {
  std::string output;   // lines for $GITHUB_OUTPUT
  std::string summary;  // for $GITHUB_STEP_SUMMARY, or the log
};

// The matrix of the drop-branch backfill: how many shards of at most
// `per_shard` mutants the plan makes (`shards=`), and their numbers as a JSON
// array (`shard_list=`). `mutants` is what `mutate generate --out` wrote, and
// `problems` what its --problems_out did, a line for each file left out. More
// shards than a matrix holds jobs is an error.
absl::StatusOr<StepResult> PlanShards(std::string_view mutants,
                                      std::string_view problems, int per_shard);

struct EarlierGroupsRequest {
  std::string repository;  // OWNER/NAME, as GITHUB_REPOSITORY
  std::string run_id;      // of the asking run, as GITHUB_RUN_ID
  int group = 0;           // the group that the asking run judges
  std::string directory;   // where the results go, one directory per group
};

// Downloads the artifact `mutation-group-G` of the newest unexpired run on this
// repository's main, for each group G, into `directory`/G: the own group's is
// what a run is compared with, the others' make the score. `previous_label=` of
// the output names the run of the own group, or nothing. A group whose listing
// is empty has no earlier run (a first one, or an expired one). A listing or a
// download that fails is an error, never "no earlier run": every survivor would
// read as new, and the score would lose a group.
absl::StatusOr<StepResult> FetchEarlierGroups(
    const EarlierGroupsRequest &request, CommandRunner &runner);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_WORKFLOW_STEPS_H_
