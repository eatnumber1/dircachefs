// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A program that does something before another one, or in its place: the git
// that fails and the tools that leave a file behind, in the self-check of the
// history gate (history_gate_test.cc). The kernel starts it for a script whose
// first line names it, and gives it the script's path before the arguments.
// The lines after the first are done in order, until a `when` that does not
// hold:

//   run PROGRAM: the program that runs at the end, with the arguments; it comes
//     first;
//   when-word WORD: whether an argument is WORD;
//   when-last WORD: whether the last one is;
//   when-args WORD WORD...: whether these are the arguments;
//   when-within TEXT: whether an argument holds TEXT;
//   when-file PATH: whether there is a file PATH;
//   when-file-says TEXT PATH: whether TEXT is what it holds, but for spaces
//     around it;
//   when-parent NAME: whether the process that started this one is a NAME;
//   leave FILE: writes FILE into the directory --workspace=DIRECTORY names;
//   copy PATH FILE: writes the pid of the process that started this one, and
//     what PATH holds, to FILE;
//   signal parent|self NUMBER: sends the signal;
//   exit CODE: ends here.

// WEXITSTATUS: misc-include-cleaner attributes the POSIX macros to this C
// header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro is defined here.
#include <stdlib.h>

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/span_of.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using Words = std::vector<std::string>;

int Number(std::string_view text) {
  int number = 0;
  static_cast<void>(absl::SimpleAtoi(text, &number));
  return number;
}

// What the file at `path` holds, but for spaces around it.
std::string Holds(std::string_view path) {
  return std::string(absl::StripAsciiWhitespace(ScriptReadFile(path).value()));
}

bool ParentIs(std::string_view name) {
  return Holds(absl::StrCat("/proc/", syscalls::getppid(), "/comm")) == name;
}

// Whether the condition `line` holds for `args`; none if it is an action.
std::optional<bool> Condition(std::string_view line, const Words &args) {
  std::pair<std::string_view, std::string_view> parts =
      absl::StrSplit(line, absl::MaxSplits(' ', 1));
  auto [verb, rest] = parts;
  if (verb == "when-word") return absl::c_linear_search(args, rest);
  if (verb == "when-last") return args.back() == rest;
  if (verb == "when-args") return absl::StrJoin(args, " ") == rest;
  if (verb == "when-within") {
    return absl::StrContains(absl::StrJoin(args, "\n"), rest);
  }
  if (verb == "when-file") return ScriptReadFile(rest).ok();
  if (verb == "when-file-says") {
    size_t space = rest.find(' ');
    return Holds(rest.substr(space + 1)) == rest.substr(0, space);
  }
  if (verb == "when-parent") return ParentIs(rest);
  return std::nullopt;
}

// Writes the file `name` into the directory that --workspace= names.
absl::Status Leave(std::string_view name, const Words &args) {
  for (std::string_view arg : args) {
    if (!absl::ConsumePrefix(&arg, "--workspace=")) continue;
    RETURN_IF_ERROR(ScriptWriteFile(absl::StrCat(arg, "/", name), "x"));
  }
  return absl::OkStatus();
}

absl::Status Act(const Words &action, const Words &args) {
  const std::string &verb = action.front();
  if (verb == "leave") return Leave(action.at(1), args);
  if (verb == "copy") {
    return ScriptWriteFile(action.at(2),
                           absl::StrCat(syscalls::getppid(), "\n",
                                        ScriptReadFile(action.at(1)).value()));
  }
  // `signal`.
  pid_t pid =
      action.at(1) == "parent" ? syscalls::getppid() : syscalls::getpid();
  return syscalls::kill(pid, Number(action.at(2)));
}

absl::StatusOr<int> Run(std::string_view script, Words args) {
  std::string text = ScriptReadFile(script).value();
  std::vector<std::string_view> lines =
      absl::StrSplit(text, '\n', absl::SkipEmpty());
  std::string_view program = absl::StripPrefix(lines.at(1), "run ");
  for (std::string_view line : std::span(lines).subspan(2)) {
    if (std::optional<bool> holds = Condition(line, args); holds.has_value()) {
      if (!*holds) break;
      continue;
    }
    Words action = absl::StrSplit(line, ' ');
    if (action.front() == "exit") return Number(action.at(1));
    RETURN_IF_ERROR(Act(action, args));
  }
  args.insert(args.begin(), std::string(program));
  // It ends when this process does.
  ProgramRun run =
      RunProgram(program, args, Capture::kNothing, {.die_with_caller = true})
          .value();
  return WEXITSTATUS(run.wait_status);
}

}  // namespace
}  // namespace dcfs

// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *absl_nonnull> words =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  // A run that cannot do its part ends the program with the error.
  return dcfs::Run(words[1], {words.begin() + 2, words.end()}).value();
}
