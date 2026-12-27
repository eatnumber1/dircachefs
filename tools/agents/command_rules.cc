// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents/command_rules.h"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "groundrules/refusal.h"
#include "re2/re2.h"
#include "tools/agents/shell_command.h"

namespace dcfs {
namespace {

using Words = std::span<const std::string>;

constexpr Rule kNoSedInPlace("docs/rules/agents/no-sed-in-place.md");
constexpr Rule kNoDirectTestRun("docs/rules/process/no-direct-test-run.md");

// What an option of sed says.
struct SedOption {
  bool edits_in_place = false;
  bool takes_next = false;  // its value is the next word
};

// Reads an option. GNU sed takes a long one that is cut short, as `--in-pl`,
// and -i in a cluster and with a suffix.
SedOption ReadSedOption(std::string_view argument) {
  constexpr std::string_view kInPlace = "--in-place";
  if (argument.starts_with("--")) {
    return {.edits_in_place =
                kInPlace.starts_with(argument.substr(0, argument.find('='))),
            .takes_next =
                IsOneOf(argument, {"--expression", "--file", "--line-length"})};
  }
  if (!argument.starts_with('-')) return {};
  size_t decides = argument.find_first_of("iefl", 1);
  if (decides == std::string_view::npos) return {};
  if (argument[decides] == 'i') return {.edits_in_place = true};
  return {.takes_next = decides + 1 == argument.size()};
}

bool EditsInPlace(Words arguments) {
  bool is_value = false;
  for (const std::string &argument : arguments) {
    if (std::exchange(is_value, false)) continue;
    if (argument == "--") return false;
    SedOption option = ReadSedOption(argument);
    if (option.edits_in_place) return true;
    is_value = option.takes_next;
  }
  return false;
}

bool IsTestName(std::string_view name) {
  static const absl::NoDestructor<RE2> kTest(R"(_test(\.py|\.sh)?$)");
  return RE2::PartialMatch(name, *kTest);
}

// An option of python that takes a value (python(1)).
struct PythonOption {
  // Its letter, or 0 if it takes none.
  char letter = 0;
  // Empty: it is the next word.
  std::string_view value;
};

PythonOption ReadPythonOption(std::string_view argument) {
  if (argument == "--check-hash-based-pycs") return {.letter = 'X'};
  if (argument.starts_with("--")) return {};
  // The first of a cluster that takes a value takes the rest of it.
  size_t takes = argument.find_first_of("cmWX", 1);
  if (takes == std::string_view::npos) return {};
  return {.letter = argument[takes], .value = argument.substr(takes + 1)};
}

// The test that `python -m` runs with `module`, or empty.
std::string TestOfModule(std::string_view module) {
  std::string_view package = module.substr(0, module.find('.'));
  if (!IsOneOf(package, {"unittest", "pytest"}) && !IsTestName(module)) {
    return "";
  }
  return absl::StrCat("-m ", module);
}

// The test that `python` runs with `arguments`, or empty.
std::string TestOfPython(Words arguments) {
  while (!arguments.empty() && arguments.front().starts_with('-')) {
    std::string_view argument = arguments.front();
    arguments = arguments.subspan(1);
    if (argument == "--") break;
    PythonOption option = ReadPythonOption(argument);
    if (option.letter == 'c') return "";
    if (option.letter == 0) continue;
    if (option.value.empty() && !arguments.empty()) {
      option.value = arguments.front();
      arguments = arguments.subspan(1);
    }
    if (option.letter == 'm') return TestOfModule(option.value);
  }
  if (arguments.empty() || !IsTestName(arguments.front())) return "";
  return arguments.front();
}

// The test that `words` run, or empty.
std::string TestOf(Words words) {
  static const absl::NoDestructor<RE2> kPython("python[0-9.]*");
  const std::string &command = words.front();
  std::string name(ProgramName(command));
  Words arguments = words.subspan(1);
  if (RE2::FullMatch(name, *kPython)) return TestOfPython(arguments);
  if (IsOneOf(name, {"pytest", "py.test"})) return name;
  if (IsShell(name)) {
    if (ScriptOf(words).has_value()) return "";
    auto script = absl::c_find_if(arguments, [](const std::string &argument) {
      return !argument.starts_with('-');
    });
    return script != arguments.end() && IsTestName(*script) ? *script : "";
  }
  return absl::StrContains(command, '/') && IsTestName(command) ? command : "";
}

}  // namespace

std::optional<Refusal> CheckSedInPlace(std::span<const RunCommand> commands) {
  for (const RunCommand &command : commands) {
    Words words = command.words;
    if (ProgramName(words.front()) != "sed" ||
        !EditsInPlace(words.subspan(1))) {
      continue;
    }
    return Refusal(
        Phrase("`", absl::StrJoin(words, " "),
               "` edits in place with sed, which has no allow rule"),
        Phrase("edit with the Edit tool (Write for a whole file); if it edits "
               "nothing, leave it out and run the rest again"),
        kNoSedInPlace);
  }
  return std::nullopt;
}

std::optional<Refusal> CheckDirectTest(std::span<const RunCommand> commands) {
  for (const RunCommand &command : commands) {
    std::string test = TestOf(command.words);
    if (test.empty()) continue;
    return Refusal(
        Phrase("`", ProgramName(command.words.front()), "` runs the test ",
               test,
               " outside Bazel, with whatever environment the shell has: one "
               "that lacks a flag for a path may write in the real home"),
        Phrase(
            "run it as `tools/bazel test //pkg:target` (--test_output=errors "
            "shows a failure)"),
        kNoDirectTestRun);
  }
  return std::nullopt;
}

}  // namespace dcfs
