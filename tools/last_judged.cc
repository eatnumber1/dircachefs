// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/last_judged.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "simdjson.h"
#include "weakens/command_runner.h"

namespace dcfs {
namespace {

// The artifacts a page lists (the API's maximum).
constexpr int kPerPage = 100;

struct MarkerRun {
  std::string head_sha;
  bool usable = false;  // not expired, and of the branch
};

struct Page {
  std::vector<MarkerRun> runs;
  size_t listed = 0;  // artifacts on the page, usable or not
};

absl::StatusOr<Page> ParsePage(std::string_view document,
                               std::string_view branch) {
  simdjson::dom::parser parser;
  simdjson::dom::element root;
  if (parser.parse(document.data(), document.size()).get(root) !=
      simdjson::SUCCESS) {
    return absl::InternalError("the artifacts API did not answer with JSON");
  }
  simdjson::dom::array artifacts;
  if (root.at_key("artifacts").get(artifacts) != simdjson::SUCCESS) {
    return absl::InternalError("the artifacts API answer has no `artifacts`");
  }
  Page page;
  for (simdjson::dom::element artifact : artifacts) {
    ++page.listed;
    bool expired = true;
    std::string_view head_branch;
    std::string_view head_sha;
    if (artifact.at_key("expired").get(expired) != simdjson::SUCCESS ||
        artifact.at_pointer("/workflow_run/head_branch").get(head_branch) !=
            simdjson::SUCCESS ||
        artifact.at_pointer("/workflow_run/head_sha").get(head_sha) !=
            simdjson::SUCCESS) {
      return absl::InternalError(
          "an artifact of the API answer has no "
          "expired, head_branch or head_sha");
    }
    page.runs.push_back({.head_sha = std::string(head_sha),
                         .usable = !expired && head_branch == branch});
  }
  return page;
}

// Whether `ancestor` is an ancestor of `head` (or the same commit). A commit
// the checkout does not have (a rebased branch's old head) is not one: git
// says so with its fatal exit code, and the next older run is tried. Any other
// answer is an error.
absl::StatusOr<bool> IsAncestor(const LastJudgedRequest &request,
                                std::string_view ancestor,
                                CommandRunner &runner) {
  std::vector<std::string> argv = {"git",
                                   "-C",
                                   request.workspace,
                                   "merge-base",
                                   "--is-ancestor",
                                   std::string(ancestor),
                                   request.head};
  absl::StatusOr<CommandResult> result = runner.Run(argv);
  if (!result.ok()) return result.status();
  if (result->exit_code == 0) return true;
  if (result->exit_code == 1 || result->exit_code == kGitFatal) return false;
  return absl::InternalError(
      absl::StrCat("git merge-base --is-ancestor ", ancestor, " exited ",
                   result->exit_code, ": ", result->output));
}

// The artifacts API's answer for page `number`, parsed.
absl::StatusOr<Page> FetchPage(const LastJudgedRequest &request, int number,
                               CommandRunner &runner) {
  std::vector<std::string> argv = {
      "gh", "api",
      absl::StrCat("repos/", request.repository, "/actions/artifacts?name=",
                   request.marker, "&per_page=", kPerPage, "&page=", number)};
  absl::StatusOr<CommandResult> answer = runner.Run(argv);
  if (!answer.ok()) return answer.status();
  if (answer->exit_code != 0) {
    return absl::InternalError(absl::StrCat("gh api of the artifacts exited ",
                                            answer->exit_code, ": ",
                                            answer->output));
  }
  return ParsePage(answer->output, request.branch);
}

// The head of the newest usable run of `page` that is an ancestor of the
// request's head, or nullopt; an error when git cannot tell.
absl::StatusOr<std::optional<std::string>> NewestAncestor(
    const LastJudgedRequest &request, const Page &page, CommandRunner &runner) {
  for (const MarkerRun &run : page.runs) {
    if (!run.usable) continue;
    absl::StatusOr<bool> ancestor = IsAncestor(request, run.head_sha, runner);
    if (!ancestor.ok()) return ancestor.status();
    if (*ancestor) return run.head_sha;
  }
  return std::nullopt;
}

absl::StatusOr<LastJudged> FromFallback(const LastJudgedRequest &request,
                                        CommandRunner &runner) {
  if (request.fallback.empty()) {
    return absl::NotFoundError(absl::StrCat("no run of ", request.branch,
                                            " passed ", request.marker,
                                            " and no fallback is named"));
  }
  absl::StatusOr<bool> ancestor = IsAncestor(request, request.fallback, runner);
  if (!ancestor.ok()) return ancestor.status();
  if (!*ancestor) {
    return absl::NotFoundError(absl::StrCat(
        "no run passed ", request.marker, " and the fallback ",
        request.fallback, " is not an ancestor of ", request.head));
  }
  return LastJudged{
      .base = request.fallback,
      .how = absl::StrCat("the oldest unjudged point (no run has passed ",
                          request.marker, " yet)")};
}

struct Move {
  std::string before;
  std::string after;
};

// The newest moves of the branch, newest first
// (docs.github.com, "List repository activities").
absl::StatusOr<std::vector<Move>> FetchMoves(const LastJudgedRequest &request,
                                             CommandRunner &runner) {
  std::vector<std::string> argv = {
      "gh", "api",
      absl::StrCat("repos/", request.repository, "/activity?ref=refs/heads/",
                   request.branch, "&per_page=", kPerPage)};
  ASSIGN_OR_RETURN(CommandResult answer, runner.Run(argv));
  if (answer.exit_code != 0) {
    return InternalErrorBuilder() << "gh api of the activity exited "
                                  << answer.exit_code << ": " << answer.output;
  }
  simdjson::dom::parser parser;
  simdjson::dom::array activities;
  if (parser.parse(answer.output.data(), answer.output.size())
          .get(activities) != simdjson::SUCCESS) {
    return InternalErrorBuilder() << "the activity API answered with no list";
  }
  std::vector<Move> moves;
  for (simdjson::dom::element activity : activities) {
    std::string_view before;
    std::string_view after;
    if (activity.at_key("before").get(before) != simdjson::SUCCESS ||
        activity.at_key("after").get(after) != simdjson::SUCCESS) {
      return InternalErrorBuilder()
             << "an activity of the API answer has no before or after";
    }
    moves.push_back(
        {.before = std::string(before), .after = std::string(after)});
  }
  return moves;
}

}  // namespace

Submits SubmitsSince(const LastJudgedRequest &request, std::string_view base,
                     CommandRunner &runner) {
  absl::StatusOr<std::vector<Move>> moves = FetchMoves(request, runner);
  if (!moves.ok()) {
    return {
        .tips = {request.head},
        .how = absl::StrCat("one range, because the moves of ", request.branch,
                            " are not known: ", moves.status().ToString())};
  }
  std::vector<std::string> tips;
  std::string at = request.head;
  for (const Move &move : *moves) {
    if (at == base) break;
    // Moves after the head are of later submits.
    if (move.after != at) {
      if (tips.empty()) continue;
      break;
    }
    tips.push_back(at);
    at = move.before;
  }
  if (at != base) {
    return {
        .tips = {request.head},
        .how = absl::StrCat("one range, because the record of the moves of ",
                            request.branch, " has a gap before ", at)};
  }
  absl::c_reverse(tips);
  return {.tips = std::move(tips),
          .how = absl::StrCat("the submits to ", request.branch,
                              ", by GitHub's record of its moves")};
}

absl::StatusOr<LastJudged> FindLastJudged(const LastJudgedRequest &request,
                                          CommandRunner &runner) {
  if (request.repository.empty() || request.branch.empty() ||
      request.marker.empty() || request.head.empty()) {
    return absl::InvalidArgumentError(
        "a repository, a branch, a marker and a head are needed");
  }
  for (int number = 1;; ++number) {
    absl::StatusOr<Page> page = FetchPage(request, number, runner);
    if (!page.ok()) return page.status();
    absl::StatusOr<std::optional<std::string>> found =
        NewestAncestor(request, *page, runner);
    if (!found.ok()) return found.status();
    if (found->has_value()) {
      return LastJudged{
          .base = **found,
          .how = absl::StrCat("the head of the newest run of ", request.branch,
                              " that passed ", request.marker)};
    }
    if (page->listed < static_cast<size_t>(kPerPage)) break;
  }
  return FromFallback(request, runner);
}

}  // namespace dcfs
