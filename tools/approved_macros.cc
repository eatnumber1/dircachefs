// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/approved_macros.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

constexpr std::string_view kAllowed =
    "cppcoreguidelines-macro-usage.AllowedRegexp";
constexpr std::string_view kIgnored =
    "readability-identifier-naming.MacroDefinitionIgnoredRegexp";
// Exempt in general. That a name of this shape is a guard is SourceProblems's.
constexpr std::string_view kGuards = "[A-Z][A-Z0-9_]*_H_";

struct Directive {
  std::string_view keyword;
  std::string_view name;
  std::string_view rest;
};

std::vector<Directive> Directives(std::string_view text) {
  static const absl::NoDestructor<RE2> kDirective(
      R"((?m)^[ \t]*#[ \t]*(\w+)[ \t]*(\w*)([^\n]*))");
  std::vector<Directive> directives;
  Directive found;
  while (RE2::FindAndConsume(&text, *kDirective, &found.keyword, &found.name,
                             &found.rest)) {
    directives.push_back(found);
  }
  return directives;
}

// The name of the header guard of a file with `directives`: an `#ifndef` and a
// `#define` of it with no body come first and an `#endif` last. Empty without
// one.
std::string_view GuardOf(std::span<const Directive> directives) {
  static const absl::NoDestructor<RE2> kNoBody(R"(\s*(?://.*|/\*.*)?)");
  if (directives.empty() || directives.back().keyword != "endif") return "";
  const Directive &first = directives.front();
  if (first.keyword != "ifndef") return "";
  const Directive &second = directives[1];
  bool is_guard = second.keyword == "define" && second.name == first.name &&
                  RE2::FullMatch(second.rest, *kNoBody);
  return is_guard ? first.name : "";
}

}  // namespace

absl::StatusOr<std::vector<ApprovedMacro>> ParseApprovedMacros(
    std::string_view text) {
  static const absl::NoDestructor<RE2> kLine(
      R"(([A-Za-z_]\w*)\|(prefixed|exempt|third_party)\|\d{4}-\d\d-\d\d\|([^|]*)\|.*\S.*)");
  std::vector<ApprovedMacro> macros;
  absl::btree_set<std::string> names;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (line.starts_with('#') || absl::StripAsciiWhitespace(line).empty()) {
      continue;
    }
    ApprovedMacro macro;
    std::string_view kind;
    if (!RE2::FullMatch(line, *kLine, &macro.name, &kind, &macro.allowance)) {
      return InvalidArgumentErrorBuilder()
             << "not name|prefixed, exempt or third_party|date|allowance|"
                "russ's words: "
             << line;
    }
    if (kind == "prefixed" && !macro.name.starts_with("DCFS_")) {
      return InvalidArgumentErrorBuilder()
             << macro.name << " is marked prefixed and does not start with "
             << "DCFS_";
    }
    if (kind == "exempt") macro.kind = MacroKind::kExempt;
    if (kind == "third_party") macro.kind = MacroKind::kThirdParty;
    if (!names.insert(macro.name).second) {
      return InvalidArgumentErrorBuilder() << macro.name << " is listed twice";
    }
    macros.push_back(macro);
  }
  return macros;
}

absl::btree_map<std::string, std::string> MacroOptions(
    std::span<const ApprovedMacro> macros) {
  absl::btree_set<std::string_view> ignored = {kGuards};
  for (const ApprovedMacro &macro : macros) {
    if (macro.kind != MacroKind::kPrefixed) ignored.insert(macro.name);
  }
  return {{std::string(kAllowed), "'^$'"},
          {std::string(kIgnored),
           absl::StrCat("'^(", absl::StrJoin(ignored, "|"), ")$'")}};
}

std::vector<std::string> ConfigProblems(std::span<const ApprovedMacro> macros,
                                        std::string_view config) {
  std::vector<std::string> problems;
  absl::btree_set<std::string_view> lines;
  for (std::string_view line : absl::StrSplit(config, '\n')) {
    lines.insert(absl::StripAsciiWhitespace(line));
  }
  for (const auto &[key, value] : MacroOptions(macros)) {
    if (lines.contains(absl::StrCat(key, ": ", value))) continue;
    problems.push_back(absl::StrCat(
        ".clang-tidy: ", key, " is not ", value,
        ", which tools/approved_macros.txt gives; fix: run `tools/bazel run "
        "//tools:approved_macros -- --write`"));
  }
  return problems;
}

std::string WithMacroOptions(std::span<const ApprovedMacro> macros,
                             std::string_view config) {
  std::vector<std::string> lines = absl::StrSplit(config, '\n');
  for (const auto &[key, value] : MacroOptions(macros)) {
    std::string start = absl::StrCat("  ", key, ": ");
    for (std::string &line : lines) {
      if (line.starts_with(start)) line = absl::StrCat(start, value);
    }
  }
  return absl::StrJoin(lines, "\n");
}

std::vector<std::string> SourceProblems(
    std::span<const ApprovedMacro> macros,
    const absl::btree_map<std::string, std::string> &sources) {
  absl::btree_set<std::string_view> listed;
  for (const ApprovedMacro &macro : macros) listed.insert(macro.name);
  absl::btree_set<std::string_view> defined;
  std::vector<std::string> problems;
  for (const auto &[path, text] : sources) {
    std::vector<Directive> directives = Directives(text);
    std::string_view guard = GuardOf(directives);
    for (const Directive &directive : directives) {
      if (directive.keyword != "define" || directive.name == guard) continue;
      defined.insert(directive.name);
      if (listed.contains(directive.name)) continue;
      problems.push_back(absl::StrCat(
          path, ": macro ", directive.name,
          " is not in tools/approved_macros.txt: a new macro needs russ's "
          "approval; report it instead of adding it to the list"));
    }
  }
  for (std::string_view name : listed) {
    if (defined.contains(name)) continue;
    problems.push_back(absl::StrCat("tools/approved_macros.txt: ", name,
                                    " is listed but defined nowhere: take it "
                                    "out"));
  }
  return problems;
}

}  // namespace dcfs
