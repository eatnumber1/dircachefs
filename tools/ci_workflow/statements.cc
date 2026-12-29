// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/statements.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "checks/shell_statement.h"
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

// What the shell gets of `script`.
std::string ShellText(std::string_view script) {
  std::vector<std::string_view> lines = absl::StrSplit(script, '\n');
  std::string_view first = absl::StripAsciiWhitespace(lines.front());
  bool is_literal = first.starts_with('|');
  bool is_folded = first.starts_with('>');
  if (is_literal || is_folded) lines.erase(lines.begin());
  return is_literal ? absl::StrJoin(lines, "\n") : Folded(lines, is_folded);
}

}  // namespace

bool IsOneStatement(std::string_view script) {
  // GitHub replaces its own expressions before the shell sees them.
  static const absl::NoDestructor<RE2> kExpression(R"(\$\{\{.*?\}\})");
  std::string text(script);
  RE2::GlobalReplace(&text, *kExpression, "x");
  return groundrules::IsOneShellStatement(ShellText(text));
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
