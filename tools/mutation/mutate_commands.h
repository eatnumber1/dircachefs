// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The commands of the mutation tester (README.md).
#ifndef DCFS_TOOLS_MUTATION_MUTATE_COMMANDS_H_
#define DCFS_TOOLS_MUTATION_MUTATE_COMMANDS_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "tools/mutation/program_host.h"
#include "tools/mutation/run_limits.h"
#include "weakens/command_runner.h"

namespace dcfs {

// The exit codes. A survivor is a finding, not a failure, unless the caller
// asks; the jobs of the rotation fail on an error of the tools alone.
inline constexpr int kMutateSurvivor = 1;
inline constexpr int kMutateError = 2;

// The flags, each as main() describes it. An empty text is one that was not
// given.
struct MutateFlags {
  std::string workspace;
  // Which mutants.
  std::string lang = "cpp";
  std::vector<std::string> modules = {};
  std::string scope = {};
  std::string arid = {};
  std::string sets = {};
  std::string equivalent = {};
  std::vector<std::string> operators = {};
  bool from_graph = false;
  std::string files = {};
  std::string range = {};
  std::string group = {};
  bool all = false;
  std::optional<int> seed = std::nullopt;
  std::optional<int> per_function = std::nullopt;
  std::optional<int> max_mutants = std::nullopt;
  std::string only = {};
  std::string shard = {};
  int sample = 0;
  // How they run.
  std::vector<std::string> bazel = {};
  int jobs = 1;
  std::string scratch = {};
  std::string killers = {};
  std::string tier = "medium";
  int timeout = 0;
  int baseline_timeout = 0;
  bool baseline = true;
  std::optional<int> time_budget = std::nullopt;
  bool outside_tests = false;
  bool count_killers = false;
  std::string reach = {};
  int batch = 1;
  std::string trim_disk_cache = {};
  bool show_output = false;
  bool fail_on_survivor = false;
  // Files that a command reads.
  std::string mutants = {};
  std::string testlogs = {};
  std::string bep = {};
  std::string shards_dir = {};
  std::string groups_dir = {};
  std::string previous_label = {};
  std::string plan_problems = {};
  std::string plan_skipped = {};
  // Files that a command writes.
  std::string out = {};
  std::string result = {};
  std::string manifest_out = {};
  std::string survivors_out = {};
  std::string summary_out = {};
  std::string merged_out = {};
  std::string badge_out = {};
  std::string problems_out = {};
  std::string skipped_out = {};
};

struct MutateSurroundings {
  ProgramHost &host;
  CommandRunner &git;
  const RunSurroundings &run;
};

// Runs `command`: generate, run, changed, report, rotation or reach. `files`
// are the arguments of report. Returns the exit code; an error is one of the
// tools, whose exit code is kMutateError.
absl::StatusOr<int> RunMutateCommand(std::string_view command,
                                     const std::vector<std::string> &files,
                                     const MutateFlags &flags,
                                     const MutateSurroundings &surroundings);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_MUTATE_COMMANDS_H_
