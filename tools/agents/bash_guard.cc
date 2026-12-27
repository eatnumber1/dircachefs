// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents/bash_guard.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/strip.h"
#include "groundrules/refusal.h"
#include "simdjson.h"
#include "tools/agents/agent_checkout.h"
#include "tools/agents/bazel_rules.h"
#include "tools/agents/command_rules.h"
#include "tools/agents/git_rules.h"
#include "tools/agents/kill_rules.h"
#include "tools/agents/shell_command.h"

namespace dcfs {
namespace {

using Words = std::span<const std::string>;

constexpr std::string_view kKillReminder =
    "Stop a process only by its exact, checked PID (AGENTS.md, \"Kill only "
    "your own processes\").";

// A command that a tool is to run.
struct ShellCall {
  std::string command;
  std::string directory;  // or empty if the input does not say
  bool is_subagents = false;
};

// The string `key` of `object`, or nullopt.
std::optional<std::string> StringAt(const simdjson::dom::object &object,
                                    std::string_view key) {
  std::string_view value;
  if (object.at_key(key).get(value) != simdjson::SUCCESS) return std::nullopt;
  return std::string(value);
}

Refusal BadInput(const Phrase &what) {
  return {what,
          Phrase("Claude Code gives its PreToolUse hooks another input "
                 "than the guard knows: bring JudgeHookInput up to date "
                 "with https://code.claude.com/docs/en/hooks#pretooluse"),
          Rule("tools/agents/README.md")};
}

// Reads `input` into `call`. The refusal of one that is not as documented.
// `call` stays empty if no shell runs.
std::optional<Refusal> ReadCall(std::string_view input,
                                std::optional<ShellCall> &call) {
  simdjson::dom::parser parser;
  simdjson::dom::object hook;
  if (parser.parse(input.data(), input.size()).get(hook) != simdjson::SUCCESS) {
    return BadInput(Phrase("the hook input is no JSON object"));
  }
  std::optional<std::string> tool = StringAt(hook, "tool_name");
  if (!tool.has_value()) {
    return BadInput(Phrase("the hook input has no string `tool_name`"));
  }
  // Monitor runs a command in the background, by the rules of Bash
  // (https://code.claude.com/docs/en/tools-reference).
  if (!IsOneOf(*tool, {"Bash", "Monitor"})) return std::nullopt;
  std::optional<std::string> command;
  simdjson::dom::object arguments;
  if (hook.at_key("tool_input").get(arguments) == simdjson::SUCCESS) {
    command = StringAt(arguments, "command");
    // It watches a socket, and runs no shell.
    if (tool == "Monitor" &&
        arguments.at_key("command").error() != simdjson::SUCCESS &&
        arguments.at_key("ws").error() == simdjson::SUCCESS) {
      return std::nullopt;
    }
  }
  if (!command.has_value()) {
    return BadInput(Phrase("the hook input of ", *tool,
                           " has no string `tool_input.command`"));
  }
  call = {.command = *std::move(command),
          .directory = StringAt(hook, "cwd").value_or(""),
          .is_subagents = !StringAt(hook, "agent_id").value_or("").empty()};
  return std::nullopt;
}

// The directory that `words`, a cd in `directory`, goes to, or empty if that
// is not known.
std::string DirectoryAfter(Words words, std::string_view directory,
                           std::string_view home) {
  words = words.subspan(1);
  if (!words.empty() && words.front() == "--") words = words.subspan(1);
  std::string target = words.empty() ? "~" : words.front();
  for (std::string_view name : {"~", "$HOME"}) {
    std::string_view rest = target;
    if (absl::ConsumePrefix(&rest, name) &&
        (rest.empty() || rest.starts_with('/'))) {
      target = absl::StrCat(home, rest);
      break;
    }
  }
  if (target.starts_with('-') ||
      target.find_first_of("$`*?") != std::string::npos ||
      (directory.empty() && !target.starts_with('/'))) {
    return "";
  }
  return PathFrom(directory, target);
}

// Judges the simple commands of a call in order.
class CallJudge {
 public:
  CallJudge(const ShellCall &call, const GuardSetting &setting)
      : call_(call),
        setting_(setting),
        checkout_(CheckoutOf(setting.project)),
        directory_(call.directory) {}

  GuardVerdict Judge() && {
    // An unread command is allowed.
    std::vector<SimpleCommand> commands =
        ParseShellCommand(call_.command).value_or(std::vector<SimpleCommand>());
    Add(CheckStash(commands));
    Add(CheckPipedBazel(commands));
    for (const SimpleCommand &command : commands) JudgeCommand(command);
    if (verdict_.refusals.empty()) {
      verdict_.context = absl::StrJoin(notes_, "\n");
    }
    return std::move(verdict_);
  }

 private:
  void Add(std::optional<Refusal> refusal) {
    if (refusal.has_value()) verdict_.refusals.push_back(*std::move(refusal));
  }

  void JudgeCommand(const SimpleCommand &command) {
    std::vector<RunCommand> all = AllCommandsOf(command);
    if (all.empty()) return;
    Add(CheckDirectTest(all));
    Add(CheckKill(all, checkout_, setting_.processes, notes_));
    Add(CheckSedInPlace(all));
    Add(CheckSkippedHook(all));
    JudgeInPlace(all.front().words);
  }

  // Judges `words` by the rules that ask where they run or what ran before.
  void JudgeInPlace(Words words) {
    std::string_view name = ProgramName(words.front());
    if (name == "cd") {
      directory_ = DirectoryAfter(words, directory_, setting_.home);
    } else if (IsOneOf(name, {"pkill", "pgrep"})) {
      Add(CheckMatchesItself(words, call_.command));
    } else if (IsBazel(words)) {
      Add(CheckRunFast(words));
      if (!checkout_.lane.empty() || call_.is_subagents) {
        Add(CheckLane(checkout_, directory_));
      }
    } else if (std::optional<GitCommand> git =
                   ReadGitCommand(words, directory_)) {
      if (!is_clean_) Add(CheckResetHard(*git, setting_.is_dirty));
      is_clean_ |= CleansTree(*git);
    }
    if (IsOneOf(name, {"kill", "pkill"}) &&
        !absl::c_linear_search(notes_, kKillReminder)) {
      notes_.insert(notes_.begin(), std::string(kKillReminder));
    }
  }

  const ShellCall &call_;
  const GuardSetting &setting_;
  AgentCheckout checkout_;
  // Where the next command runs, or empty if that is not known.
  std::string directory_;
  // Whether a command before left no change to a tracked file.
  bool is_clean_ = false;
  std::vector<std::string> notes_;
  GuardVerdict verdict_;
};

}  // namespace

GuardVerdict JudgeHookInput(std::string_view input,
                            const GuardSetting &setting) {
  std::optional<ShellCall> call;
  if (std::optional<Refusal> refusal = ReadCall(input, call)) {
    return {.refusals = {*std::move(refusal)}};
  }
  if (!call.has_value()) return {};
  return CallJudge(*call, setting).Judge();
}

}  // namespace dcfs
