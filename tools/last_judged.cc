// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/last_judged.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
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

}  // namespace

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
