// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/commit_subjects_hook.h"

#include <sys/stat.h>

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/syscalls.h"
#include "groundrules/refusal.h"
#include "tools/commit_subjects.h"
#include "weakens/command_runner.h"

namespace dcfs {
namespace {

// A tool the hook runs: its binary in the hooks directory, and the files of
// the tree whose change makes an installed copy stale.
struct HookTool {
  std::string_view name;
  // Pathspecs (gitglossary(7)), with a space between two.
  std::string_view sources;
};

// The exit code of a tool that refuses (kWeakensRejected of groundrules and
// tools/grows.h kGrowsRefused, which are the same); 2 is no verdict.
constexpr int kRefusedExit = 3;

constexpr std::array<HookTool, 2> kTools = {{
    // MODULE.bazel pins groundrules, which most of it is made from.
    {.name = "weakens_tool", .sources = "tools/weakens_* MODULE.bazel"},
    {.name = "grows_tool", .sources = "tools/grows*"},
}};

constexpr char kInstall[] = "tools/bazel run //tools:install_hooks";

// The ref that names main in a lane, a clone of the main checkout: the one
// the history gate reads (tools/history_gate_main.cc).
constexpr char kMainRef[] = "origin/main";

// The place of weakens_tool in kTools.
constexpr std::size_t kWeakensTool = 0;

// What a tool printed that is refused: its name and its report.
struct ToolReport {
  std::string name;
  std::string report;
};

std::string Trimmed(const absl::StatusOr<CommandResult> &result) {
  return std::string(absl::StripAsciiWhitespace(result->output));
}

// The first line of `text`, for a warning.
std::string FirstLine(std::string_view text) {
  return std::string(
      absl::StripAsciiWhitespace(text.substr(0, text.find('\n'))));
}

bool NewerThan(const struct stat &a, const struct stat &b) {
  return a.st_mtim.tv_sec != b.st_mtim.tv_sec
             ? a.st_mtim.tv_sec > b.st_mtim.tv_sec
             : a.st_mtim.tv_nsec > b.st_mtim.tv_nsec;
}

enum class Fit { kReady, kMissing, kStale };

// Whether a source of `tool` is newer than `installed`; a source list git
// cannot give is no staleness.
bool SourceNewerThan(CommandRunner &runner, const CommitToolsInput &input,
                     const HookTool &tool, const struct stat &installed) {
  std::vector<std::string> list = {"git", "ls-files", "--"};
  for (std::string_view pathspec : absl::StrSplit(tool.sources, ' ')) {
    list.emplace_back(pathspec);
  }
  absl::StatusOr<CommandResult> listed = runner.Run(list);
  if (!listed.ok() || listed->exit_code != 0) return false;
  for (std::string_view file :
       absl::StrSplit(listed->output, '\n', absl::SkipEmpty())) {
    absl::StatusOr<struct stat> source =
        syscalls::stat(absl::StrCat(input.workspace, "/", file));
    if (source.ok() && NewerThan(*source, installed)) return true;
  }
  return false;
}

// Whether the installed copy of `tool` is there and no older than its
// sources, as the hook's own check of commit_subjects* is (one `git
// ls-files`, no build).
Fit FitOf(CommandRunner &runner, const CommitToolsInput &input,
          const HookTool &tool) {
  absl::StatusOr<struct stat> installed =
      syscalls::stat(absl::StrCat(input.tools_directory, "/", tool.name));
  if (installed.ok()) {
    return SourceNewerThan(runner, input, tool, *installed) ? Fit::kStale
                                                            : Fit::kReady;
  }
  return Fit::kMissing;
}

// The commit `message` and `tree` make on top of `parent`, unreferenced.
absl::StatusOr<std::string> BuildCommit(CommandRunner &runner,
                                        const std::string &tree,
                                        const std::string &parent,
                                        const std::string &message) {
  absl::StatusOr<CommandResult> built = runner.Run(std::vector<std::string>{
      "git", "commit-tree", tree, "-p", parent, "-m", message});
  if (!built.ok()) return built.status();
  if (built->exit_code != 0) {
    return absl::InternalError(absl::StrCat("git commit-tree exit ",
                                            built->exit_code, ": ",
                                            FirstLine(built->output)));
  }
  return Trimmed(built);
}

// The tools of `ready` over `first` to `last`: those that refuse them, in
// `refused`; one that cannot judge them gives a warning.
void Judge(CommandRunner &runner, const CommitToolsInput &input,
           const std::vector<const HookTool *> &ready, const std::string &first,
           const std::string &last, std::vector<ToolReport> *refused,
           std::vector<std::string> *warnings) {
  for (const HookTool *tool : ready) {
    absl::StatusOr<CommandResult> run = runner.Run(std::vector<std::string>{
        absl::StrCat(input.tools_directory, "/", tool->name),
        absl::StrCat("--workspace=", input.workspace),
        absl::StrCat("--first=", first), absl::StrCat("--last=", last)});
    if (run.ok() && run->exit_code == 0) continue;
    if (run.ok() && run->exit_code == kRefusedExit) {
      refused->emplace_back(
          ToolReport{.name = std::string(tool->name), .report = run->output});
      continue;
    }
    warnings->push_back(absl::StrCat(
        "commit-msg: ", tool->name, " could not judge this commit (",
        run.ok() ? absl::StrCat("exit ", run->exit_code, ": ",
                                FirstLine(run->output))
                 : run.status().ToString(),
        "); the history gate decides; run: ", kInstall));
  }
}

Refusal RefusalOf(const HookTool &tool) {
  if (tool.name == "weakens_tool") {
    return {
        Phrase("weakens_tool refuses this commit (its report is above)"),
        Phrase("restore what the report names, or add the `Weakens: FILE TEST: "
               "WHY` line it prints, with the reason in place of WHY, to "
               "the message's last paragraph; write a waiver it names in the "
               "form it prints"),
        Rule("docs/rules/process/test-weakening.md")};
  }
  return {Phrase("grows_tool refuses this commit (its report is above)"),
          Phrase("take the new rows out of the list, or add a `Grows: PATH "
                 "REASON` line to the message's last paragraph"),
          Rule("docs/rules/process/test-weakening.md")};
}

// Whether `git rev-parse --verify --quiet REV` finds REV: a failure of git
// itself is `error`.
bool Exists(CommandRunner &runner, std::string_view revision, bool *error) {
  absl::StatusOr<CommandResult> found = runner.Run(std::vector<std::string>{
      "git", "rev-parse", "--verify", "--quiet", std::string(revision)});
  constexpr int kAbsent = 1;
  *error =
      !found.ok() || (found->exit_code != 0 && found->exit_code != kAbsent);
  return !*error && found->exit_code == 0;
}

// The tools of `ready` over the commit `tree` and the input's message make on
// `parent`; false, with a warning in `verdict`, when that commit cannot be
// built.
bool Round(CommandRunner &runner, const CommitToolsInput &input,
           const std::vector<const HookTool *> &ready, const std::string &tree,
           const std::string &parent, std::vector<ToolReport> *refused,
           CommitToolsVerdict *verdict) {
  absl::StatusOr<std::string> commit =
      BuildCommit(runner, tree, parent, input.message);
  if (!commit.ok()) {
    verdict->warnings.push_back(
        absl::StrCat("commit-msg: cannot build the commit to check (",
                     commit.status().ToString(),
                     "); the Weakens: and Grows: checks are skipped"));
    return false;
  }
  Judge(runner, input, ready, *commit, *commit, refused, &verdict->warnings);
  return true;
}

// The tools of `kTools` that `refused` names, in the order of `kTools`.
std::vector<const HookTool *> ToolsOf(const std::vector<ToolReport> &refused) {
  std::vector<const HookTool *> tools;
  for (const HookTool &tool : kTools) {
    for (const ToolReport &report : refused) {
      if (report.name == tool.name) tools.push_back(&tool);
    }
  }
  return tools;
}

// The reports of `first` whose tool is in `second` too.
std::vector<ToolReport> InBoth(const std::vector<ToolReport> &first,
                               const std::vector<ToolReport> &second) {
  std::vector<ToolReport> both;
  for (const ToolReport &report : first) {
    for (const ToolReport &other : second) {
      if (other.name == report.name) both.push_back(report);
    }
  }
  return both;
}

// The tools of `kTools` that are installed and fresh, in `ready`; the
// warning that says which are not, in `verdict`.
std::vector<const HookTool *> ReadyTools(CommandRunner &runner,
                                         const CommitToolsInput &input,
                                         CommitToolsVerdict *verdict) {
  std::vector<const HookTool *> ready;
  std::vector<std::string> unfit;
  for (const HookTool &tool : kTools) {
    if (FitOf(runner, input, tool) == Fit::kReady) {
      ready.push_back(&tool);
    } else {
      unfit.emplace_back(tool.name);
    }
  }
  if (!unfit.empty()) {
    verdict->warnings.push_back(absl::StrCat(
        "commit-msg: ", absl::StrJoin(unfit, ", "), " in ",
        input.tools_directory,
        " is missing or older than its sources, so it is not run; run: ",
        kInstall));
  }
  return ready;
}

// The warning that main cannot be learned, so a refusal that rests on it
// does not stand: a false refusal is worse than a miss. True, for the caller
// to return as "accepted".
bool CannotTell(CommitToolsVerdict *verdict, std::string_view why) {
  verdict->warnings.push_back(
      absl::StrCat("commit-msg: cannot tell what main is (", why,
                   "); the history gate decides"));
  return true;
}

// Brings origin/main up to date, once: lanes fetch from each other and seldom
// from origin, so the ref is thousands of commits behind (4,089 in lane-35
// on 2026-12-22) and a range that long always holds some `Weakens:` line,
// which would waive any refusal. Only a local origin is fetched, the main
// checkout a lane was cloned from: the main checkout's own origin is GitHub,
// and a commit hook does not go to the network. FETCH_HEAD, which landing
// scripts use, is not written. Empty when origin/main is now known, else why
// it cannot be.
std::string RefreshMain(CommandRunner &runner) {
  absl::StatusOr<CommandResult> url = runner.Run(
      std::vector<std::string>{"git", "remote", "get-url", "origin"});
  if (!url.ok() || url->exit_code != 0) return "there is no remote origin";
  std::string where = Trimmed(url);
  if (!where.starts_with('/')) {
    return absl::StrCat("origin (", where, ") is not a local path");
  }
  absl::StatusOr<CommandResult> fetched = runner.Run(
      std::vector<std::string>{"git", "fetch", "--quiet", "--no-tags",
                               "--no-write-fetch-head", "origin", "main"});
  if (!fetched.ok() || fetched->exit_code != 0) {
    return "git fetch origin main failed";
  }
  bool error = false;
  if (!Exists(runner, kMainRef, &error)) return "there is no origin/main";
  return "";
}

// Whether weakens_tool, judging the whole branch the commit on `parent` ends
// as the history gate judges the range, accepts it: there a test case an
// earlier commit of the branch added and this one drops is no finding, and a
// `Weakens:` reason of any commit of the range waives the findings it names.
// The branch starts after the merge base of `parent` and the refreshed
// kMainRef. An empty range, the commit being the first of its branch, is no
// branch to judge: the refusal stands (false), as the gate's own judgement of
// one commit does. A merge base or range git cannot give is main not known: a
// warning, and accepted.
bool BranchAccepts(CommandRunner &runner, const CommitToolsInput &input,
                   const std::string &tree, const std::string &parent,
                   CommitToolsVerdict *verdict) {
  absl::StatusOr<CommandResult> base = runner.Run(
      std::vector<std::string>{"git", "merge-base", kMainRef, parent});
  if (!base.ok() || base->exit_code != 0) {
    return CannotTell(verdict, "origin/main has no merge base with the branch");
  }
  absl::StatusOr<CommandResult> range = runner.Run(
      std::vector<std::string>{"git", "rev-list", "--reverse",
                               absl::StrCat(Trimmed(base), "..", parent)});
  if (!range.ok() || range->exit_code != 0) {
    return CannotTell(verdict, "git cannot list the branch");
  }
  std::string first = FirstLine(range->output);
  if (first.empty()) return false;
  absl::StatusOr<std::string> commit =
      BuildCommit(runner, tree, parent, input.message);
  if (!commit.ok()) {
    verdict->warnings.push_back(absl::StrCat(
        "commit-msg: cannot build the commit to check (",
        commit.status().ToString(), "); the history gate decides"));
    return true;
  }
  std::vector<ToolReport> refused;
  Judge(runner, input, {&kTools[kWeakensTool]}, first, *commit, &refused,
        &verdict->warnings);
  return refused.empty();
}

// Drops the refusal of weakens_tool in `refused` if it does not hold over the
// branch, on top of HEAD or of HEAD~1 (the commit may amend HEAD), or if main
// cannot be learned.
void DropWhatTheBranchAccepts(CommandRunner &runner,
                              const CommitToolsInput &input,
                              const std::string &tree,
                              std::vector<ToolReport> *refused,
                              CommitToolsVerdict *verdict) {
  auto weakens = absl::c_find_if(*refused, [](const ToolReport &report) {
    return report.name == kTools[kWeakensTool].name;
  });
  if (weakens == refused->end()) return;
  std::string why = RefreshMain(runner);
  bool error = false;
  if (!why.empty()
          ? CannotTell(verdict, why)
          : BranchAccepts(runner, input, tree, "HEAD", verdict) ||
                (Exists(runner, "HEAD~1", &error) &&
                 BranchAccepts(runner, input, tree, "HEAD~1", verdict))) {
    refused->erase(weakens);
  }
}

// Whether the commit being made is one to judge: a merge commit is the
// merge's own, a first commit has nothing to lose, and a git that cannot say
// is no verdict.
bool IsOrdinaryCommit(CommandRunner &runner) {
  bool error = false;
  return !Exists(runner, "MERGE_HEAD", &error) && !error &&
         Exists(runner, "HEAD^{commit}", &error);
}

// The tools of `ready` that refuse the commit, in `refused`; false, with a
// warning in `verdict`, when the commit cannot be built.
bool Refusals(CommandRunner &runner, const CommitToolsInput &input,
              const std::vector<const HookTool *> &ready,
              std::vector<ToolReport> *refused, CommitToolsVerdict *verdict) {
  absl::StatusOr<CommandResult> written =
      runner.Run(std::vector<std::string>{"git", "write-tree"});
  if (!written.ok() || written->exit_code != 0) {
    verdict->warnings.emplace_back(
        "commit-msg: git write-tree failed, so the Weakens: and Grows: "
        "checks are skipped; the history gate decides");
    return false;
  }
  std::string tree = Trimmed(written);
  if (!Round(runner, input, ready, tree, "HEAD", refused, verdict)) {
    return false;
  }
  // `git commit --amend` replaces HEAD, whose parent is the base: the tools
  // that refused run again over the commit on HEAD~1, and only a tool that
  // refuses both refuses.
  bool error = false;
  if (!refused->empty() && Exists(runner, "HEAD~1", &error)) {
    std::vector<ToolReport> second;
    if (!Round(runner, input, ToolsOf(*refused), tree, "HEAD~1", &second,
               verdict)) {
      return false;
    }
    *refused = InBoth(*refused, second);
  }
  DropWhatTheBranchAccepts(runner, input, tree, refused, verdict);
  return true;
}

}  // namespace

std::string HookToolsDirectory(CommandRunner &runner) {
  absl::StatusOr<CommandResult> common = runner.Run(std::vector<std::string>{
      "git", "rev-parse", "--path-format=absolute", "--git-common-dir"});
  if (!common.ok() || common->exit_code != 0) return "";
  return absl::StrCat(Trimmed(common), "/dcfs-hooks");
}

CommitToolsVerdict CheckCommitTools(CommandRunner &runner,
                                    const CommitToolsInput &input) {
  CommitToolsVerdict verdict;
  std::vector<const HookTool *> ready = ReadyTools(runner, input, &verdict);
  if (ready.empty() || !IsOrdinaryCommit(runner)) return verdict;
  std::vector<ToolReport> refused;
  if (!Refusals(runner, input, ready, &refused, &verdict)) return verdict;
  for (const ToolReport &report : refused) {
    absl::StrAppend(&verdict.reports, report.report);
    for (const HookTool &tool : kTools) {
      if (tool.name == report.name) {
        verdict.refusals.emplace_back(RefusalOf(tool));
      }
    }
  }
  return verdict;
}

CommitHookResult RunCommitMessageHook(CommandRunner &runner,
                                      std::string_view text) {
  std::vector<CommitMessage> messages = ParseCommitMessages(text);
  std::vector<Refusal> problems = CheckCommitMessages(messages, true, runner);
  if (!problems.empty()) {
    return {.exit_code = 1, .error_output = Report(problems)};
  }
  // `commit-msg<TAB>MESSAGE<NUL>`: the message as git will commit it.
  std::string_view message = text.substr(text.find('\t') + 1);
  message = message.substr(0, message.find('\0'));
  CommitToolsVerdict tools =
      CheckCommitTools(runner, {.message = std::string(message),
                                .tools_directory = HookToolsDirectory(runner)});
  std::string out = absl::StrCat(absl::StrJoin(tools.warnings, "\n"),
                                 tools.warnings.empty() ? "" : "\n");
  absl::StrAppend(&out, tools.reports, Report(tools.refusals));
  return {.exit_code = tools.refusals.empty() ? 0 : 1, .error_output = out};
}

}  // namespace dcfs
