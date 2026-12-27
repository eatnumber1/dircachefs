// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/workflow_steps.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/status.h"
#include "simdjson.h"
#include "weakens/command_runner.h"

namespace dcfs {
namespace {

// The most jobs that GitHub makes of one matrix.
constexpr size_t kMatrixJobs = 256;
// The groups of the rotation, one for each day of the week.
constexpr int kGroups = 7;
// The artifacts of one page of the API, its largest.
constexpr int kListed = 100;
constexpr std::string_view kMain = "main";

struct EarlierRun {
  std::string id;
  std::string created_at;
};

absl::StatusOr<std::string> Gh(CommandRunner &runner,
                               std::vector<std::string> arguments) {
  arguments.insert(arguments.begin(), "gh");
  ASSIGN_OR_RETURN(CommandResult result, runner.Run(arguments));
  if (result.exit_code != 0) {
    return InternalErrorBuilder() << absl::StrJoin(arguments, " ") << " exited "
                                  << result.exit_code << ": " << result.output;
  }
  return std::move(result.output);
}

// The run of an artifact that serves, or none for one that has expired, that
// the asking run uploaded, or that is of another branch or a fork's: a fork's
// pull request can upload one of the same name from a branch called main.
absl::StatusOr<std::optional<EarlierRun>> Usable(
    simdjson::dom::element artifact, std::string_view own_run) {
  bool expired = true;
  uint64_t run = 0;
  uint64_t repository = 0;
  uint64_t head_repository = 0;
  std::string_view branch;
  std::string_view created_at;
  if (artifact.at_key("expired").get(expired) != simdjson::SUCCESS ||
      artifact.at_key("created_at").get(created_at) != simdjson::SUCCESS ||
      artifact.at_pointer("/workflow_run/id").get(run) != simdjson::SUCCESS ||
      artifact.at_pointer("/workflow_run/repository_id").get(repository) !=
          simdjson::SUCCESS) {
    return InternalErrorBuilder()
           << "an artifact of the API's answer has no expired, created_at, run "
              "id or repository id";
  }
  // Both are null for the run of a fork that is gone.
  if (artifact.at_pointer("/workflow_run/head_repository_id")
              .get(head_repository) != simdjson::SUCCESS ||
      artifact.at_pointer("/workflow_run/head_branch").get(branch) !=
          simdjson::SUCCESS) {
    return std::nullopt;
  }
  std::string id = absl::StrCat(run);
  if (expired || id == own_run || branch != kMain ||
      head_repository != repository) {
    return std::nullopt;
  }
  return EarlierRun{.id = id, .created_at = std::string(created_at)};
}

// The newest run of a listing that serves.
absl::StatusOr<std::optional<EarlierRun>> Newest(std::string_view listing,
                                                 std::string_view own_run) {
  simdjson::dom::parser parser;
  simdjson::dom::array artifacts;
  if (parser.parse(listing.data(), listing.size())
          .at_key("artifacts")
          .get(artifacts) != simdjson::SUCCESS) {
    return InternalErrorBuilder() << "the artifacts API did not list artifacts";
  }
  std::optional<EarlierRun> newest;
  for (simdjson::dom::element artifact : artifacts) {
    ASSIGN_OR_RETURN(std::optional<EarlierRun> run, Usable(artifact, own_run));
    // ISO 8601 timestamps of one zone sort as text.
    if (run.has_value() &&
        (!newest.has_value() || run->created_at >= newest->created_at)) {
      newest = run;
    }
  }
  return newest;
}

}  // namespace

absl::StatusOr<StepResult> PlanShards(std::string_view mutants,
                                      std::string_view problems,
                                      int per_shard) {
  if (per_shard <= 0) {
    return InvalidArgumentErrorBuilder()
           << "a shard holds at least one mutant, not " << per_shard;
  }
  simdjson::dom::parser parser;
  simdjson::dom::array listed;
  if (parser.parse(mutants.data(), mutants.size()).get(listed) !=
      simdjson::SUCCESS) {
    return InvalidArgumentErrorBuilder() << "the mutants are no JSON array";
  }
  // Not array.size(), which stops counting at 2^24 - 1.
  size_t count = 0;
  for ([[maybe_unused]] simdjson::dom::element mutant : listed) ++count;
  size_t of_one = static_cast<size_t>(per_shard);
  size_t shards = (count + of_one - 1) / of_one;
  if (shards > kMatrixJobs) {
    return InvalidArgumentErrorBuilder()
           << shards << " shards: a matrix holds " << kMatrixJobs
           << " jobs; raise MUTANTS_PER_SHARD";
  }
  std::vector<size_t> numbers;
  for (size_t shard = 1; shard <= shards; ++shard) numbers.push_back(shard);
  return StepResult{.output = absl::StrCat("shards=", shards, "\nshard_list=[",
                                           absl::StrJoin(numbers, ","), "]\n"),
                    .summary = absl::StrCat(
                        count, " drop-branch mutants in ", shards,
                        " shards of at most ", per_shard, ".\nFiles left out: ",
                        absl::c_count(problems, '\n'), ".\n")};
}

absl::StatusOr<StepResult> FetchEarlierGroups(
    const EarlierGroupsRequest &request, CommandRunner &runner) {
  if (request.repository.empty() || request.run_id.empty() ||
      request.directory.empty() || request.group < 1 ||
      request.group > kGroups) {
    return InvalidArgumentErrorBuilder()
           << "a repository, a run, a directory and a group of 1 to " << kGroups
           << " are needed";
  }
  StepResult result;
  std::string label;
  for (int group = 1; group <= kGroups; ++group) {
    std::string name = absl::StrCat("mutation-group-", group);
    ASSIGN_OR_RETURN(
        std::string listing,
        Gh(runner, {"api", absl::StrCat("repos/", request.repository,
                                        "/actions/artifacts?name=", name,
                                        "&per_page=", kListed)}));
    ASSIGN_OR_RETURN(std::optional<EarlierRun> run,
                     Newest(listing, request.run_id));
    if (!run.has_value()) {
      absl::StrAppend(&result.summary, name, ": no earlier run\n");
      continue;
    }
    RETURN_IF_ERROR(Gh(runner, {"run", "download", run->id, "--repo",
                                request.repository, "--name", name, "--dir",
                                absl::StrCat(request.directory, "/", group)})
                        .status());
    std::string found = absl::StrCat("run ", run->id, " of ", run->created_at);
    absl::StrAppend(&result.summary, name, ": ", found, "\n");
    if (group == request.group) label = found;
  }
  result.output = absl::StrCat("previous_label=", label, "\n");
  return result;
}

}  // namespace dcfs
