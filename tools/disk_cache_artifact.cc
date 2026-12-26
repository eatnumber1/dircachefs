// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/disk_cache_artifact.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "simdjson.h"
#include "tools/command_runner.h"

namespace dcfs {
namespace {

// The artifacts one listing asks for (the API's page holds up to 100).
constexpr int kListed = 30;
constexpr std::string_view kWorkflow = ".github/workflows/ci.yml";
// Some events show the ref after the path.
constexpr std::string_view kWorkflowOnMain =
    ".github/workflows/ci.yml@refs/heads/main";

struct Candidate {
  std::string id;
  std::string run_id;
  std::string created_at;
};

struct Run {
  std::string head_repository;  // empty when the API has none (deleted fork)
  std::string head_branch;
  std::string event;
  std::string path;
};

absl::StatusOr<std::string> Ask(CommandRunner &runner,
                                const std::string &endpoint) {
  std::vector<std::string> argv = {"gh", "api", endpoint};
  absl::StatusOr<CommandResult> answer = runner.Run(argv);
  if (!answer.ok()) return answer.status();
  if (answer->exit_code != 0) {
    return InternalErrorBuilder()
           << "gh api " << endpoint << " exited " << answer->exit_code << ": "
           << answer->output;
  }
  return answer->output;
}

// The unexpired artifacts of a listing, newest first.
absl::StatusOr<std::vector<Candidate>> ParseListing(std::string_view document) {
  simdjson::dom::parser parser;
  simdjson::dom::element root;
  simdjson::dom::array artifacts;
  if (parser.parse(document.data(), document.size()).get(root) !=
          simdjson::SUCCESS ||
      root.at_key("artifacts").get(artifacts) != simdjson::SUCCESS) {
    return InternalErrorBuilder() << "the artifacts API did not list artifacts";
  }
  std::vector<Candidate> out;
  for (simdjson::dom::element artifact : artifacts) {
    bool expired = true;
    uint64_t id = 0;
    uint64_t run_id = 0;
    std::string_view created_at;
    if (artifact.at_key("expired").get(expired) != simdjson::SUCCESS ||
        artifact.at_key("id").get(id) != simdjson::SUCCESS ||
        artifact.at_pointer("/workflow_run/id").get(run_id) !=
            simdjson::SUCCESS ||
        artifact.at_key("created_at").get(created_at) != simdjson::SUCCESS) {
      return InternalErrorBuilder()
             << "an artifact of the API answer has no expired, id, created_at "
                "or run id";
    }
    if (expired) continue;
    out.push_back({.id = absl::StrCat(id),
                   .run_id = absl::StrCat(run_id),
                   .created_at = std::string(created_at)});
  }
  // ISO 8601 timestamps of one zone sort as text.
  absl::c_stable_sort(out, [](const Candidate &a, const Candidate &b) {
    return a.created_at > b.created_at;
  });
  return out;
}

std::string Text(simdjson::dom::element root, std::string_view pointer) {
  std::string_view value;
  if (root.at_pointer(pointer).get(value) != simdjson::SUCCESS) return "";
  return std::string(value);
}

absl::StatusOr<Run> ParseRun(std::string_view document) {
  simdjson::dom::parser parser;
  simdjson::dom::element root;
  if (parser.parse(document.data(), document.size()).get(root) !=
      simdjson::SUCCESS) {
    return InternalErrorBuilder() << "the runs API did not answer with JSON";
  }
  return Run{.head_repository = Text(root, "/head_repository/full_name"),
             .head_branch = Text(root, "/head_branch"),
             .event = Text(root, "/event"),
             .path = Text(root, "/path")};
}

bool Trusted(const Run &run, std::string_view repository) {
  if (run.head_repository != repository) return false;
  if (run.head_branch != "main") return false;
  if (run.event != "push" && run.event != "schedule" &&
      run.event != "workflow_dispatch") {
    return false;
  }
  return run.path == kWorkflow || run.path == kWorkflowOnMain;
}

bool NameIsPlain(std::string_view name) {
  return !name.empty() && absl::c_all_of(name, [](unsigned char c) {
    return absl::ascii_isalnum(c) || c == '-' || c == '_';
  });
}

// The newest trusted artifact of one name, or none; a skipped one is noted.
absl::StatusOr<std::optional<DiskArtifact>> ChooseByName(
    const DiskArtifactRequest &request, const std::string &name,
    CommandRunner &runner, std::vector<std::string> &notes) {
  absl::StatusOr<std::string> listing =
      Ask(runner, absl::StrCat("repos/", request.repository,
                               "/actions/artifacts?name=", name,
                               "&per_page=", kListed));
  if (!listing.ok()) return listing.status();
  absl::StatusOr<std::vector<Candidate>> candidates = ParseListing(*listing);
  if (!candidates.ok()) return candidates.status();
  for (const Candidate &candidate : *candidates) {
    absl::StatusOr<std::string> answer =
        Ask(runner, absl::StrCat("repos/", request.repository, "/actions/runs/",
                                 candidate.run_id));
    if (!answer.ok()) return answer.status();
    absl::StatusOr<Run> run = ParseRun(*answer);
    if (!run.ok()) return run.status();
    if (Trusted(*run, request.repository)) {
      return DiskArtifact{
          .id = candidate.id, .run_id = candidate.run_id, .name = name};
    }
    notes.push_back(absl::StrCat("artifact ", candidate.id,
                                 " skipped: its run ", candidate.run_id,
                                 " is not a trusted one"));
  }
  return std::nullopt;
}

}  // namespace

absl::StatusOr<DiskArtifactChoice> ChooseDiskArtifact(
    const DiskArtifactRequest &request, CommandRunner &runner) {
  if (request.repository.empty() || request.names.empty() ||
      !absl::c_all_of(request.names, NameIsPlain)) {
    return InvalidArgumentErrorBuilder()
           << "a repository and plain artifact names are needed";
  }
  DiskArtifactChoice choice;
  for (const std::string &name : request.names) {
    absl::StatusOr<std::optional<DiskArtifact>> found =
        ChooseByName(request, name, runner, choice.notes);
    if (!found.ok()) return found.status();
    if (found->has_value()) {
      choice.taken = **found;
      return choice;
    }
  }
  return choice;
}

std::string GithubOutput(const DiskArtifact &taken) {
  return absl::StrCat("artifact-id=", taken.id, "\nrun-id=", taken.run_id,
                      "\nname=", taken.name, "\n");
}

}  // namespace dcfs
