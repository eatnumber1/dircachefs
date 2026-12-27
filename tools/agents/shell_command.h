// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Reads the text of a shell command as the simple commands it runs. It is for
// a guard against known mistakes and no shell: it expands nothing, and a text
// that it cannot read is not read at all.
#ifndef DCFS_TOOLS_AGENTS_SHELL_COMMAND_H_
#define DCFS_TOOLS_AGENTS_SHELL_COMMAND_H_

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

// How a simple command follows the one before it.
enum class Joint : uint8_t {
  kSequence,  // the first, or after a `;`, a `&`, a newline or a parenthesis
  kAnd,
  kOr,
  kPipe,
};

struct SimpleCommand {
  // The words, without their quotes and without the redirections.
  std::vector<std::string> words;
  Joint joint = Joint::kSequence;
};

// The simple commands of `text` in order, those in parentheses and in `$(...)`
// too, or nullopt if a quote or a here-document does not end. Those of a
// `<(...)` or `>(...)` come after the chain that it stands in, which has `<()`
// in its place. A comment, the body of a here-document and what a quoted string
// holds are no commands.
std::optional<std::vector<SimpleCommand>> ParseShellCommand(
    std::string_view text);

// Whether `word` is among `words`.
bool IsOneOf(std::string_view word,
             std::initializer_list<std::string_view> words);

// The part of a path after its last `/`.
std::string_view ProgramName(std::string_view path);

// The words from the command on that assignments, reserved words and
// programs such as `timeout` lead to: `kill 1` for `timeout 5 sudo -u x kill
// 1`. Empty if they lead to none.
std::vector<std::string> RealCommand(std::span<const std::string> words);

// Whether `name` is a shell that runs a script file or `-c` text.
bool IsShell(std::string_view name);

// The text that `eval` or the `-c` of a shell runs, or nullopt.
std::optional<std::string> ScriptOf(std::span<const std::string> command);

struct RunCommand {
  // What RealCommand gives, never empty.
  std::vector<std::string> words;
  Joint joint = Joint::kSequence;
  // For a command that xargs or parallel completes from its input: the whole
  // line of that program. Otherwise empty.
  std::string completed_by = {};
};

// The commands that `command` runs by itself: that of `sh -c` and `eval`, of
// xargs and parallel, and of find's -exec. It does not look into those.
std::vector<RunCommand> CommandsRunBy(const RunCommand &command);

// `command` and every command that it runs, at any depth.
std::vector<RunCommand> AllCommandsOf(const SimpleCommand &command);

}  // namespace dcfs

#endif  // DCFS_TOOLS_AGENTS_SHELL_COMMAND_H_
