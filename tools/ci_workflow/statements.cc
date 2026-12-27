// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/statements.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "re2/re2.h"
#include "tools/ci_workflow/workflow.h"

namespace dcfs {
namespace {

// `lines` as YAML folds them into one, but for a line that is empty or, in
// `>` text, more indented than the first: it keeps its newlines.
std::string Folded(const std::vector<std::string_view> &lines,
                   bool keeps_indented) {
  std::string text;
  size_t indentation = lines.front().find_first_not_of(' ');
  for (std::string_view line : lines) {
    size_t begin = line.find_first_not_of(' ');
    bool kept = begin == std::string_view::npos ||
                (keeps_indented && begin > indentation);
    absl::StrAppend(&text, kept ? "\n" : " ", line, kept ? "\n" : "");
  }
  return text;
}

// The lines that the shell gets of `script`, without the empty ones and with a
// line that ends in a backslash joined to the next.
std::vector<std::string> ShellLines(std::string_view script) {
  std::vector<std::string_view> lines = absl::StrSplit(script, '\n');
  std::string_view first = absl::StripAsciiWhitespace(lines.front());
  bool is_literal = first.starts_with('|');
  bool is_folded = first.starts_with('>');
  if (is_literal || is_folded) lines.erase(lines.begin());
  std::string text =
      is_literal ? absl::StrJoin(lines, "\n") : Folded(lines, is_folded);
  text = absl::StrReplaceAll(text, {{"\\\n", " "}});
  return absl::StrSplit(text, '\n', absl::SkipWhitespace());
}

// What of the shell line `line` is in no quotes. A `$( )` inside quotes is
// outside them again.
std::string Unquoted(std::string_view line) {
  static const absl::NoDestructor<RE2> kEscaped(R"(\\.)");
  static const absl::NoDestructor<RE2> kSingleQuoted("'[^']*'");
  std::string unquoted;
  // The open `"` and `$(`, the innermost last.
  std::string open;
  while (!line.empty()) {
    bool quoted = open.ends_with('"');
    if (RE2::Consume(&line, *kEscaped)) continue;
    if (absl::ConsumePrefix(&line, "$(")) {
      open.push_back('(');
    } else if (line.front() == (quoted ? '"' : ')') && !open.empty()) {
      open.pop_back();
      line.remove_prefix(1);
    } else if (absl::ConsumePrefix(&line, "\"")) {
      open.push_back('"');
    } else if (quoted) {
      line.remove_prefix(1);
    } else if (!RE2::Consume(&line, *kSingleQuoted)) {
      unquoted.push_back(line.front());
      line.remove_prefix(1);
    }
  }
  return unquoted;
}

// Whether the shell line `line` holds an operator that ends a command.
bool HasOperator(std::string_view line) {
  // The `&` of `>&2` and `2>&1` names a descriptor.
  static const absl::NoDestructor<RE2> kOperator(R"([;|]|(?:^|[^>])&)");
  return RE2::PartialMatch(Unquoted(line), *kOperator);
}

}  // namespace

bool IsOneStatement(std::string_view script) {
  // GitHub replaces its own expressions before the shell sees them.
  static const absl::NoDestructor<RE2> kExpression(R"(\$\{\{.*?\}\})");
  std::string text(script);
  RE2::GlobalReplace(&text, *kExpression, "x");
  std::vector<std::string> lines = ShellLines(text);
  // A backtick runs commands of its own, in double quotes too.
  return lines.size() == 1 && !absl::StrContains(lines.front(), '`') &&
         !HasOperator(lines.front());
}

std::vector<std::string> StepsOfSeveralStatements(
    std::string_view file, const std::vector<WorkflowStep> &steps) {
  std::vector<std::string> found;
  for (const WorkflowStep &step : steps) {
    if (step.script.empty() || IsOneStatement(step.script) ||
        ProgramRunAlone(step.script).has_value()) {
      continue;
    }
    found.push_back(absl::StrCat(file, "|", step.job, "|", step.name));
  }
  return found;
}

}  // namespace dcfs
