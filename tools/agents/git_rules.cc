// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents/git_rules.h"

#include <cstddef>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/functional/function_ref.h"
#include "absl/strings/match.h"
#include "groundrules/refusal.h"
#include "tools/agents/agent_checkout.h"
#include "tools/agents/shell_command.h"

namespace dcfs {
namespace {

constexpr Rule kNoResetHardDirty("docs/rules/process/no-reset-hard-dirty.md");
constexpr Rule kNoCommitNoVerify("docs/rules/process/no-commit-no-verify.md");
constexpr Rule kNameTheStash("docs/rules/process/name-the-stash.md");

// What an option of git commit or git merge says.
struct HookOption {
  bool skips_hook = false;
  bool takes_next = false;  // its value is the next word
};

// Reads an option (git-commit(1), git-merge(1)). git takes a long one that is
// cut short, as `--no-veri`. The -n of a merge is --no-stat.
HookOption ReadHookOption(std::string_view argument, bool is_commit) {
  constexpr std::string_view kNoVerify = "--no-verify";
  constexpr std::string_view kShortest = "--no-veri";
  if (argument.starts_with("--")) {
    return {.skips_hook = argument.starts_with(kShortest) &&
                          kNoVerify.starts_with(argument),
            .takes_next = IsOneOf(
                argument,
                {"--author", "--cleanup", "--date", "--file", "--fixup",
                 "--message", "--pathspec-from-file", "--reedit-message",
                 "--reuse-message", "--squash", "--template", "--trailer"})};
  }
  if (!argument.starts_with('-')) return {};
  for (size_t at = 1; at < argument.size(); ++at) {
    char letter = argument[at];
    if (letter == 'n' && is_commit) return {.skips_hook = true};
    if (absl::StrContains("CcFmt", letter)) {
      return {.takes_next = at + 1 == argument.size()};
    }
    // The rest of the word is the value of these.
    if (absl::StrContains("Su", letter)) return {};
  }
  return {};
}

bool SkipsHook(const GitCommand &command) {
  bool is_commit = command.subcommand == "commit";
  if (!is_commit && command.subcommand != "merge") return false;
  bool is_value = false;
  for (const std::string &argument : command.arguments) {
    if (std::exchange(is_value, false)) continue;
    if (argument == "--") return false;
    HookOption option = ReadHookOption(argument, is_commit);
    if (option.skips_hook) return true;
    is_value = option.takes_next;
  }
  return false;
}

// What `command` does to the stash, as `push`, or empty.
std::string StashAction(const GitCommand &command) {
  if (command.subcommand != "stash") return "";
  // `git stash -u` is `git stash push -u`.
  if (command.arguments.empty() || command.arguments.front().starts_with('-')) {
    return "push";
  }
  return command.arguments.front();
}

// Checks the commands of one list, and not those that they run.
std::optional<Refusal> CheckStashesOf(std::span<const RunCommand> commands) {
  bool has_pushed = false;
  for (const RunCommand &command : commands) {
    std::optional<GitCommand> git = ReadGitCommand(command.words, "");
    if (!git.has_value()) continue;
    std::string action = StashAction(*git);
    has_pushed |= action == "push" || action == "save";
    if (action != "drop" && action != "pop") continue;
    bool names_entry = absl::c_any_of(
        std::span(git->arguments).subspan(1),
        [](const std::string &argument) { return !argument.starts_with('-'); });
    if (names_entry && !has_pushed) continue;
    return Refusal(
        Phrase("`git stash ", action,
               "` here takes whatever entry is the newest, which is an older "
               "one if the stash before it failed or had nothing to save"),
        Phrase("run `git stash list` as a command of its own after the stash, "
               "then `git stash ",
               action, " stash@{N}` with the entry that it shows"),
        kNameTheStash);
  }
  return std::nullopt;
}

}  // namespace

std::optional<GitCommand> ReadGitCommand(std::span<const std::string> words,
                                         std::string_view directory) {
  if (ProgramName(words.front()) != "git") return std::nullopt;
  GitCommand command = {.directory = std::string(directory)};
  words = words.subspan(1);
  while (!words.empty() && words.front().starts_with('-')) {
    bool changes_directory = words.front() == "-C";
    bool takes_next = changes_directory || words.front() == "-c";
    words = words.subspan(1);
    if (!takes_next || words.empty()) continue;
    const std::string &value = words.front();
    if (changes_directory &&
        (value.starts_with('/') || !command.directory.empty())) {
      command.directory = PathFrom(command.directory, value);
    }
    words = words.subspan(1);
  }
  if (words.empty()) return std::nullopt;
  command.subcommand = words.front();
  words = words.subspan(1);
  command.arguments.assign(words.begin(), words.end());
  return command;
}

bool CleansTree(const GitCommand &command) {
  return IsOneOf(command.subcommand,
                 {"checkout", "commit", "reset", "restore", "stash", "switch"});
}

std::optional<Refusal> CheckResetHard(
    const GitCommand &command,
    absl::FunctionRef<bool(const std::string &directory)> is_dirty) {
  if (command.subcommand != "reset" ||
      !absl::c_linear_search(command.arguments, "--hard") ||
      command.directory.empty() || !is_dirty(command.directory)) {
    return std::nullopt;
  }
  return Refusal(Phrase("`git reset --hard` in ", command.directory,
                        " would discard uncommitted changes"),
                 Phrase("commit them or `git stash` first; then `git reset "
                        "--hard` is allowed"),
                 kNoResetHardDirty);
}

std::optional<Refusal> CheckSkippedHook(std::span<const RunCommand> commands) {
  for (const RunCommand &command : commands) {
    std::optional<GitCommand> git = ReadGitCommand(command.words, "");
    if (!git.has_value() || !SkipsHook(*git)) continue;
    return Refusal(
        Phrase("`git ", git->subcommand,
               "` here skips the commit-msg hook, whose check the history gate "
               "runs again on the message"),
        Phrase("run it without --no-verify (or -n) and change the message to "
               "what the hook asks for; a hook that is wrong or broken goes to "
               "Mechanization"),
        kNoCommitNoVerify);
  }
  return std::nullopt;
}

std::optional<Refusal> CheckStash(std::span<const SimpleCommand> commands) {
  std::vector<RunCommand> first;
  for (const SimpleCommand &command : commands) {
    std::vector<std::string> words = RealCommand(command.words);
    if (words.empty()) continue;
    first.push_back({.words = std::move(words), .joint = command.joint});
  }
  std::vector<std::vector<RunCommand>> lists = {std::move(first)};
  // Ends: what a command runs is shorter than the command.
  for (size_t next = 0; next < lists.size(); ++next) {
    if (std::optional<Refusal> refusal = CheckStashesOf(lists[next])) {
      return refusal;
    }
    std::vector<std::vector<RunCommand>> inner;
    for (const RunCommand &command : lists[next]) {
      inner.push_back(CommandsRunBy(command));
    }
    absl::c_move(inner, std::back_inserter(lists));
  }
  return std::nullopt;
}

}  // namespace dcfs
