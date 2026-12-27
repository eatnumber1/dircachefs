// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/sbom/osv_inputs.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/time/civil_time.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "re2/re2.h"
#include "tools/command_runner.h"
#include "tools/osv_ignores.h"
#include "tools/sbom/pins.h"
#include "tools/sbom/sbom.h"

namespace dcfs {
namespace {

// The commit that `tag` names in the repository `repo`; empty if there is no
// such tag.
absl::StatusOr<std::string> TagCommit(CommandRunner &runner,
                                      const std::string &repo,
                                      std::string_view tag) {
  std::string ref = absl::StrCat("refs/tags/", tag);
  // An annotated tag is an object of its own; ^{} is the commit it is on.
  std::string peeled = absl::StrCat(ref, "^{}");
  std::vector<std::string> argv = {"git", "ls-remote", repo, ref, peeled};
  ASSIGN_OR_RETURN(CommandResult result, runner.Run(argv));
  if (result.exit_code != 0) {
    return InternalErrorBuilder()
           << absl::StrJoin(argv, " ") << ": exit " << result.exit_code << "\n"
           << result.output;
  }
  absl::btree_map<std::string_view, std::string_view> commits;
  for (std::string_view line : absl::StrSplit(result.output, '\n')) {
    std::vector<std::string_view> fields = absl::StrSplit(line, '\t');
    if (fields.size() == 2) commits[fields[1]] = fields[0];
  }
  auto found = commits.find(peeled);
  if (found == commits.end()) found = commits.find(ref);
  return std::string(found == commits.end() ? "" : found->second);
}

}  // namespace

absl::StatusOr<std::vector<std::string>> IgnoreProblems(std::string_view config,
                                                        absl::CivilDay today) {
  ASSIGN_OR_RETURN(std::vector<OsvIgnore> ignores, ParseOsvIgnores(config));
  std::vector<std::string> problems;
  for (const OsvIgnore &ignore : ignores) {
    std::string_view id = ignore.id;
    if (id.empty()) id = "<no id>";
    if (absl::StripAsciiWhitespace(ignore.reason).empty()) {
      problems.push_back(absl::StrCat(id, ": ignore has no reason"));
    }
    if (!ignore.until.has_value()) {
      problems.push_back(
          absl::StrCat(id, ": ignore has no ignoreUntil (expiry) date"));
    } else if (*ignore.until < today) {
      problems.push_back(absl::StrCat(id, ": ignore expired on ",
                                      absl::FormatCivilTime(*ignore.until)));
    }
  }
  return problems;
}

absl::StatusOr<std::vector<std::string>> TagProblems(
    CommandRunner &runner,
    const absl::btree_map<std::string, ShippedPin> &shipped) {
  std::vector<std::string> problems;
  for (const auto &[module, pin] : shipped) {
    // A module that git_override pins by its commit: no tag to have moved.
    if (pin.tag.empty()) continue;
    ASSIGN_OR_RETURN(std::string commit, TagCommit(runner, pin.repo, pin.tag));
    if (commit.empty()) {
      problems.push_back(
          absl::StrCat(module, ": tag ", pin.tag, " not found in ", pin.repo));
    } else if (commit != pin.commit) {
      problems.push_back(absl::StrCat(module, ": tag ", pin.tag,
                                      " moved: upstream ", commit,
                                      ", pins.json ", pin.commit));
    }
  }
  return problems;
}

absl::StatusOr<std::vector<std::string>> WriteGitRoots(
    const Sbom &sbom, std::string_view directory) {
  static const absl::NoDestructor<RE2> kCommit("[0-9a-f]{40}");
  RETURN_IF_ERROR(MakeDirectory(directory));
  std::vector<std::string> roots;
  for (const SbomComponent &component : sbom.components) {
    if (component.IsDebian()) continue;
    std::string_view commit = component.Property("dcfs:commit");
    if (!RE2::FullMatch(commit, *kCommit) || component.repository.empty()) {
      return InvalidArgumentErrorBuilder()
             << component.name
             << ": no dcfs:commit and repository to write a git root for";
    }
    std::string root = absl::StrCat(directory, "/", component.name);
    std::string git = absl::StrCat(root, "/.git");
    for (const std::string &made : {root, git, absl::StrCat(git, "/objects"),
                                    absl::StrCat(git, "/refs")}) {
      RETURN_IF_ERROR(MakeDirectory(made));
    }
    RETURN_IF_ERROR(WriteStringToFile(absl::StrCat(git, "/HEAD"),
                                      absl::StrCat(commit, "\n")));
    RETURN_IF_ERROR(WriteStringToFile(
        absl::StrCat(git, "/config"),
        absl::StrCat("[core]\n\trepositoryformatversion = 0\n\tbare = false\n"
                     "[remote \"origin\"]\n\turl = ",
                     component.repository, "\n")));
    roots.push_back(component.name);
  }
  return roots;
}

std::string JoinLocks(const std::vector<std::string> &texts) {
  absl::btree_set<std::string_view> lines;
  for (std::string_view text : texts) {
    for (std::string_view line :
         absl::StrSplit(text, '\n', absl::SkipEmpty())) {
      lines.insert(line);
    }
  }
  if (lines.empty()) return "";
  return absl::StrCat(absl::StrJoin(lines, "\n"), "\n");
}

}  // namespace dcfs
