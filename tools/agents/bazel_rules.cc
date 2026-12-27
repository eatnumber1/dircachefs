// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents/bazel_rules.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/strings/match.h"
#include "groundrules/refusal.h"
#include "tools/agents/agent_checkout.h"
#include "tools/agents/shell_command.h"

namespace dcfs {
namespace {

using Words = std::span<const std::string>;

constexpr Rule kCdIntoLane("docs/rules/agents/cd-into-lane.md");
constexpr Rule kNoBazelRunFast("docs/rules/process/no-bazel-run-fast.md");
constexpr Rule kNoPipeBazel("docs/rules/process/no-pipe-bazel.md");

// Whether `option` holds its value or has none. Only then is the word after a
// startup option known to be none of its value.
// https://bazel.build/reference/command-line-reference#startup-options
bool IsWholeStartupOption(std::string_view option) {
  return (option.starts_with("--") && absl::StrContains(option, '=')) ||
         option == "--batch" || option == "--nobatch";
}

// The arguments of the `run` command that `words` are or may be, up to `--`.
Words ArgumentsOfRun(Words words) {
  words = words.subspan(1);
  words = words.first(
      static_cast<size_t>(absl::c_find(words, "--") - words.begin()));
  auto command = absl::c_find_if(
      words, [](std::string_view word) { return !IsWholeStartupOption(word); });
  // After a startup option whose value may be the next word, any `run` may be
  // the command.
  if (command != words.end() && command->starts_with('-')) {
    command = std::find(command, words.end(), "run");
  }
  if (command == words.end() || *command != "run") return {};
  return words.subspan(static_cast<size_t>(command - words.begin()) + 1);
}

// Whether pipefail is on after `words`, a `set` command, if it was `before`.
bool PipefailAfter(Words words, bool before) {
  for (size_t at = 1; at < words.size(); ++at) {
    std::string_view option = words[at - 1];
    if (words[at] == "pipefail" && option.ends_with('o') &&
        (option.starts_with('-') || option.starts_with('+'))) {
      before = option.starts_with('-');
    }
  }
  return before;
}

// Whether an `&&` comes in `commands`, those after a pipeline, before the end
// of its chain.
bool IsFollowedByAnd(std::span<const SimpleCommand> commands) {
  auto decides = absl::c_find_if(commands, [](const SimpleCommand &command) {
    return command.joint == Joint::kSequence || command.joint == Joint::kAnd;
  });
  return decides != commands.end() && decides->joint == Joint::kAnd;
}

// The pager that a Bazel before it in `pipeline` writes to, or empty.
std::string PagerOf(std::span<const SimpleCommand> pipeline) {
  bool has_bazel = false;
  for (const SimpleCommand &command : pipeline) {
    std::vector<std::string> words = RealCommand(command.words);
    if (words.empty()) continue;
    std::string_view name = ProgramName(words.front());
    if (has_bazel && IsOneOf(name, {"tail", "head", "grep"})) {
      return std::string(name);
    }
    has_bazel |= IsBazel(words);
  }
  return "";
}

}  // namespace

bool IsBazel(std::span<const std::string> words) {
  return IsOneOf(ProgramName(words.front()), {"bazel", "bazelisk"});
}

std::optional<Refusal> CheckRunFast(std::span<const std::string> words) {
  Words arguments = ArgumentsOfRun(words);
  bool is_value = false;
  bool is_fast = false;
  for (std::string_view argument : arguments) {
    is_fast |= argument == "--config=fast" || (is_value && argument == "fast");
    is_value = argument == "--config";
  }
  if (!is_fast) return std::nullopt;
  return Refusal(
      Phrase("`bazel run --config=fast` fails: only `bazel test` has the "
             "configuration `fast` (`test:fast` in .bazelrc)"),
      Phrase("drop `--config=fast` from `bazel run`; to pass it to a tool, put "
             "it after `--`, as in `--bazel_flag=--config=fast`"),
      kNoBazelRunFast);
}

std::optional<Refusal> CheckLane(const AgentCheckout &checkout,
                                 std::string_view directory) {
  if (!IsInMain(checkout, directory)) return std::nullopt;
  std::string_view lane = checkout.lane.empty()
                              ? "~/Sources/dircachefs/lanes/lane-N"
                              : std::string_view(checkout.lane);
  return Refusal(
      Phrase("a Bazel command in the main checkout (", directory,
             ") starts or uses russ's server there and builds the wrong tree"),
      Phrase("start every command that runs Bazel with a `cd` into your lane: "
             "`cd ",
             lane, " && tools/bazel ...`"),
      kCdIntoLane);
}

std::optional<Refusal> CheckPipedBazel(
    std::span<const SimpleCommand> commands) {
  bool has_pipefail = false;
  while (!commands.empty()) {
    size_t size = 1;
    while (size < commands.size() && commands[size].joint == Joint::kPipe) {
      ++size;
    }
    std::span<const SimpleCommand> pipeline = commands.first(size);
    commands = commands.subspan(size);
    std::string pager = PagerOf(pipeline);
    if (!pager.empty() && !has_pipefail && IsFollowedByAnd(commands)) {
      return Refusal(
          Phrase("`bazel ... | ", pager,
                 "` in an `&&` chain hides Bazel's exit status behind the "
                 "pager's, so `&& git commit` runs when the tests fail"),
          Phrase("drop the pipe (`--config=agent` prints little), redirect to "
                 "a file and read it in a separate command, or `set -o "
                 "pipefail` first"),
          kNoPipeBazel);
    }
    for (const SimpleCommand &command : pipeline) {
      std::vector<std::string> words = RealCommand(command.words);
      if (!words.empty() && words.front() == "set") {
        has_pipefail = PipefailAfter(words, has_pipefail);
      }
    }
  }
  return std::nullopt;
}

}  // namespace dcfs
