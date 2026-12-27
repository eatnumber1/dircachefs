// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/style/verdict.h"

#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/files.h"
#include "re2/re2.h"
#include "tools/approved_macros.h"
#include "tools/style/allowlist.h"
#include "tools/style/cxx_text.h"
#include "tools/style/function_listing.h"
#include "tools/style/suppressions.h"
#include "tools/style/tidy_output.h"

namespace dcfs {
namespace {

constexpr std::string_view kThinTwinRule = "thin_syscall_twin";

constexpr AllowlistWords kStyleWords = {.path = "tools/style_checks_allow.txt",
                                        .fix = ""};
constexpr AllowlistWords kThinWords = {
    .path = "tools/thin_syscall_twin_sites.txt",
    .fix =
        "call the Backing* twin; a site on dcfs's own descriptors is a "
        "deliberate edit of"};
constexpr AllowlistWords kWalkWords = {
    .path = "tools/unordered_walk_sites.txt",
    .fix =
        "walk a sorted copy (a vector: for (id : SortedKeys(table))), or, "
        "where the order cannot escape, add a line with its reason in the "
        "comment directly above to"};

// Tests, and what only they use, may call assert.
bool MayAssert(std::string_view path) {
  static const absl::NoDestructor<RE2> kTestCode(
      R"(_test\.cc$|(^|/)testonly/)");
  return RE2::PartialMatch(path, *kTestCode);
}

void AppendAssertFindings(const Sources &sources,
                          absl::btree_set<StyleFinding> &findings) {
  static const absl::NoDestructor<RE2> kAssert(
      R"(^\s*#\s*include\s*<(?:cassert|assert\.h)>|)"
      R"((?:^|[^\w:])assert\s*\()");
  for (const auto &[path, text] : sources) {
    if (!IsOurs(path) || MayAssert(path)) {
      continue;
    }
    std::string code = CodeText(text);
    int number = 0;
    for (std::string_view line : absl::StrSplit(code, '\n')) {
      ++number;
      if (RE2::PartialMatch(line, *kAssert)) {
        findings.insert({.file = path,
                         .line = number,
                         .column = 1,
                         .rule = std::string(kCheckInProductionRule),
                         .message = ""});
      }
    }
  }
}

// A finding of the compiler's own: the file does not compile cleanly.
std::string CompilerFailure(const StyleFinding &finding) {
  return absl::StrCat(
      finding.file, ":", finding.line, ": ", finding.rule,
      ": the file does not compile cleanly under the build's flags");
}

void Append(std::vector<std::string> more, std::vector<std::string> &all) {
  absl::c_move(more, std::back_inserter(all));
}

// Each line of the walks' list has a reason in the comment directly above it:
// never the list's header, and never another line's.
std::vector<std::string> UnexplainedWalks(std::string_view list) {
  std::vector<std::string> problems;
  std::string reason;
  int number = 0;
  for (std::string_view line : absl::StrSplit(list, '\n')) {
    ++number;
    line = absl::StripAsciiWhitespace(line);
    if (line.starts_with('#') && !line.starts_with("# shrink-only:")) {
      absl::StrAppend(&reason, line, " ");
      continue;
    }
    if (!line.empty() && !line.starts_with('#') && !HasReason(reason)) {
      problems.push_back(absl::StrCat(
          kWalkWords.path, ":", number, ": ", line,
          " has no reason above it; fix: write a comment line directly above "
          "that says why the order of this walk cannot reach I/O, a statement "
          "step, a LOG or a counter, or sort the walk and delete the line"));
    }
    reason.clear();
  }
  return problems;
}

// Compares `found` with the three allowlists, each with its own rules.
absl::StatusOr<std::vector<std::string>> AllowlistsProblems(
    const Allowlist &found, const StyleLists &lists,
    const absl::btree_set<std::string> *absl_nullable scope) {
  struct List {
    std::string_view text;
    AllowlistWords words;
    std::string_view rule;  // the only one it is for; empty: the rest
  };
  std::vector<List> each = {
      {.text = lists.allowlist, .words = kStyleWords, .rule = ""},
      {.text = lists.thin_allowlist,
       .words = kThinWords,
       .rule = kThinTwinRule},
      {.text = lists.walk_allowlist,
       .words = kWalkWords,
       .rule = kUnorderedRule},
  };
  auto in_scope = [scope](const FindingKey &key) {
    return scope == nullptr || scope->contains(key.file);
  };
  StaleLines stale =
      scope == nullptr ? StaleLines::kAll : StaleLines::kSourcesOnly;
  std::vector<std::string> problems;
  for (const List &list : each) {
    ASSIGN_OR_RETURN(Allowlist allowed, ParseAllowlist(list.text));
    Allowlist judged = Filtered(found, [&](const FindingKey &key) {
      bool own_list = key.rule == kThinTwinRule || key.rule == kUnorderedRule;
      return in_scope(key) && key.rule != kDoorCallRule &&
             (list.rule.empty() ? !own_list : key.rule == list.rule);
    });
    Append(AllowlistProblems(judged, Filtered(allowed, in_scope), list.words,
                             stale),
           problems);
  }
  return problems;
}

// How many findings each rule has, and each call that kDoorCallRule reports.
std::vector<std::string> Report(const Allowlist &found) {
  absl::btree_map<std::string, int> per_rule;
  std::vector<std::string> calls;
  for (const auto &[key, count] : found.counts) {
    per_rule[key.rule] += count;
    if (key.rule == kDoorCallRule) {
      calls.push_back(absl::StrCat("report-only: ", AllowlistLine(key, count)));
    }
  }
  for (const auto &[key, values] : found.complexities) {
    per_rule[key.rule] += static_cast<int>(values.size());
  }
  std::vector<std::string> report;
  for (const auto &[rule, count] : per_rule) {
    report.push_back(
        absl::StrFormat("%6d %s%s", count, rule,
                        rule == kDoorCallRule ? " (report only)" : ""));
  }
  Append(std::move(calls), report);
  return report;
}

// The allowances of `text` (tools/approved_macros.txt) that no finding names.
absl::StatusOr<std::vector<std::string>> StaleAllowances(
    std::string_view text, const absl::flat_hash_set<std::string> &reported) {
  ASSIGN_OR_RETURN(std::vector<ApprovedMacro> macros,
                   ParseApprovedMacros(text));
  std::vector<std::string> problems;
  for (const ApprovedMacro &macro : macros) {
    if (!macro.allowance.empty() && !reported.contains(macro.name)) {
      problems.push_back(absl::StrCat(
          "tools/approved_macros.txt: the allowance of ", macro.name,
          " is stale: ", kMacroUsageRule,
          " no longer reports it (converted, or its body gained # or ##); drop "
          "the allowance field, then run `tools/bazel run "
          "//tools:approved_macros -- "
          "--write` (docs/style.md rule-macros-discouraged)"));
    }
  }
  return problems;
}

// The names in `text` (tools/approved_macros.txt) that have an allowance.
absl::StatusOr<absl::flat_hash_set<std::string>> AllowedMacros(
    std::string_view text) {
  ASSIGN_OR_RETURN(std::vector<ApprovedMacro> macros,
                   ParseApprovedMacros(text));
  absl::flat_hash_set<std::string> allowed;
  for (const ApprovedMacro &macro : macros) {
    if (!macro.allowance.empty()) {
      allowed.insert(macro.name);
    }
  }
  return allowed;
}

// What the outputs of the lint say, each thing once: a header's findings and
// failures come from every file that includes it.
struct Reported {
  absl::btree_set<StyleFinding> findings;
  absl::btree_set<std::string> failures;
  std::vector<StyleFinding> functions;
  absl::flat_hash_set<std::string> macros;
};

// Puts `finding` where it belongs in `reported`, unless it is not in a file of
// ours or it is of a macro in `allowed`.
void Take(StyleFinding finding, const absl::flat_hash_set<std::string> &allowed,
          Reported &reported) {
  if (!IsOurs(finding.file)) {
    return;
  }
  std::string macro = ReportedMacro(finding);
  if (finding.rule == kFunctionRule) {
    reported.functions.push_back(std::move(finding));
  } else if (finding.rule.starts_with("clang-diagnostic-")) {
    reported.failures.insert(CompilerFailure(finding));
  } else if (!allowed.contains(macro)) {
    reported.findings.insert(std::move(finding));
  }
  if (!macro.empty()) {
    reported.macros.insert(std::move(macro));
  }
}

}  // namespace

absl::StatusOr<LintFindings> ReadLintFindings(
    std::span<const std::string> outputs, std::string_view macros,
    const Sources &sources) {
  ASSIGN_OR_RETURN(absl::flat_hash_set<std::string> allowed,
                   AllowedMacros(macros));
  Reported reported;
  for (const std::string &path : outputs) {
    ASSIGN_OR_RETURN(std::string text, ReadFileToString(path));
    if (path.ends_with(".parse.txt")) {
      for (std::string &failure : HeaderFailures(text, ParsedHeader(path))) {
        reported.failures.insert(std::move(failure));
      }
      continue;
    }
    TidyOutput output = ParseTidyOutput(text);
    for (std::string_view failure : output.failures) {
      reported.failures.insert(absl::StrCat(path, ": ", failure));
    }
    for (StyleFinding &finding : output.findings) {
      Take(std::move(finding), allowed, reported);
    }
  }
  AppendAssertFindings(sources, reported.findings);
  return LintFindings{
      .findings = {reported.findings.begin(), reported.findings.end()},
      .functions = ListFunctions(reported.functions, sources),
      .failures = {reported.failures.begin(), reported.failures.end()},
      .macros = std::move(reported.macros)};
}

std::vector<std::string> UnanalysedProblems(
    std::string_view expected, std::span<const std::string> outputs) {
  absl::btree_set<std::string> analysed = AnalysedFiles(outputs);
  absl::btree_map<std::string, absl::btree_set<std::string>> missing;
  for (std::string_view line :
       absl::StrSplit(expected, '\n', absl::SkipWhitespace())) {
    std::pair<std::string_view, std::string> file =
        absl::StrSplit(line, absl::MaxSplits(' ', 1));
    if (file.second == "*") {
      std::string_view target = file.first.substr(file.first.rfind(':') + 1);
      file.second = absl::StrCat("*", target);
    }
    if (!analysed.contains(file.second)) {
      missing[file.first].insert(file.second);
    }
  }
  std::vector<std::string> problems;
  for (const auto &[label, files] : missing) {
    problems.push_back(absl::StrCat(
        label,
        " is not analysed by the style checks (no clang-tidy output "
        "for ",
        absl::StrJoin(files, ", "),
        "): the aspect made no output for the target; look at _shadow and "
        "_build_of in tools/style_checks.bzl (a target built only in a "
        "sanitizer configuration is analysed through them), and at its "
        "target_compatible_with; see "
        "docs/rules/style/structural-style-checks.md"));
  }
  return problems;
}

absl::StatusOr<StyleVerdict> JudgeTree(const LintFindings &found,
                                       const StyleLists &lists,
                                       const Sources &sources) {
  Allowlist tally = TallyFindings(found.findings, found.functions);
  StyleVerdict verdict{.problems = found.failures, .report = Report(tally)};
  Append(DenialProblems(lists.tidy_config), verdict.problems);
  for (const auto &[path, text] : sources) {
    Append(SuppressionProblems(path, text), verdict.problems);
  }
  ASSIGN_OR_RETURN(std::vector<std::string> unlisted,
                   AllowlistsProblems(tally, lists, /*scope=*/nullptr));
  Append(std::move(unlisted), verdict.problems);
  Append(UnexplainedWalks(lists.walk_allowlist), verdict.problems);
  ASSIGN_OR_RETURN(std::vector<std::string> stale,
                   StaleAllowances(lists.macros, found.macros));
  Append(std::move(stale), verdict.problems);
  return verdict;
}

absl::StatusOr<std::vector<std::string>> JudgeFiles(
    const LintFindings &found, const StyleLists &lists, const Sources &sources,
    const absl::btree_set<std::string> &scope) {
  std::vector<std::string> problems = found.failures;
  Append(DenialProblems(lists.tidy_config), problems);
  for (const auto &[path, text] : sources) {
    if (scope.contains(path)) {
      Append(SuppressionProblems(path, text), problems);
    }
  }
  ASSIGN_OR_RETURN(
      std::vector<std::string> unlisted,
      AllowlistsProblems(TallyFindings(found.findings, found.functions), lists,
                         &scope));
  Append(std::move(unlisted), problems);
  return problems;
}

}  // namespace dcfs
