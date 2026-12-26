// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/style/fixtures.h"

#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "re2/re2.h"
#include "tools/style/rule_fixes.h"
#include "tools/style/tidy_output.h"

namespace dcfs {
namespace {

// The lines reported or marked, each with its rule.
using Reports = absl::btree_set<std::pair<int, std::string>>;

struct Fixture {
  std::string rule;
  bool bad = false;
};

Fixture FixtureOf(std::string_view path) {
  static const absl::NoDestructor<RE2> kAtRealPath(
      R"((?:.*/)?([a-z_]+)_paths/(?:bedrock|dcfs|dcfs/testonly)/[a-z_]+\.cc)");
  static const absl::NoDestructor<RE2> kPlain(
      R"((?:.*/)?([a-z_]+?)(?:_layer)?)"
      R"((_bad|_good|_exempt_test|_exempt)?\.cc)");
  Fixture fixture;
  if (RE2::FullMatch(path, *kAtRealPath, &fixture.rule)) {
    fixture.bad = true;
    return fixture;
  }
  std::string kind;
  RE2::FullMatch(path, *kPlain, &fixture.rule, &kind);
  fixture.bad = kind == "_bad";
  return fixture;
}

Reports MarkedReports(std::string_view text, std::string_view rule) {
  Reports marked;
  int number = 0;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    ++number;
    std::optional<std::string> hit = MarkedHit(line);
    if (hit.has_value()) {
      marked.emplace(number, hit->empty() ? rule : *hit);
    }
  }
  return marked;
}

Reports Without(const Reports &left, const Reports &right) {
  Reports rest;
  absl::c_set_difference(left, right, std::inserter(rest, rest.end()));
  return rest;
}

// A problem at each of `reports` of the file `path`: `text`, where RULE is
// the rule.
void AppendProblems(std::string_view path, const Reports &reports,
                    std::string_view text,
                    std::vector<std::string> &problems) {
  for (const auto &[line, rule] : reports) {
    problems.push_back(
        absl::StrCat(path, ":", line, ": ",
                     absl::StrReplaceAll(text, {{"RULE", rule}})));
  }
}

void AppendTidyProblems(std::string_view path, const Fixture &fixture,
                        const Reports &found, const Reports &marked,
                        std::vector<std::string> &problems) {
  if (fixture.bad) {
    AppendProblems(path, Without(marked, found),
                   "the fixture marks RULE and the tool does not report it; "
                   "fix: make clang-tidy report the line (see .clang-tidy), "
                   "or drop its // HIT mark",
                   problems);
  } else {
    AppendProblems(path, found,
                   "RULE: tidy_good.cc must have no finding; fix: change the "
                   "code so clang-tidy reports nothing there",
                   problems);
  }
}

void AppendMatcherProblems(std::string_view path, const Fixture &fixture,
                           const Reports &found, const Reports &marked,
                           std::vector<std::string> &problems) {
  Reports of_rule;
  absl::c_copy_if(found, std::inserter(of_rule, of_rule.end()),
                  [&fixture](const std::pair<int, std::string> &report) {
                    return report.second == fixture.rule;
                  });
  if (!fixture.bad) {
    AppendProblems(path, of_rule,
                   "RULE reports in a file it must not; fix: change the code "
                   "so the rule does not report it, or narrow "
                   "tools/style_matchers/RULE.query",
                   problems);
    return;
  }
  AppendProblems(path, Without(marked, of_rule),
                 "RULE does not report the marked line; fix: make "
                 "tools/style_matchers/RULE.query report it, or drop its // "
                 "HIT mark",
                 problems);
  AppendProblems(path, Without(of_rule, marked),
                 "RULE reports a line that is not marked; fix: mark the line "
                 "// HIT if the report is right, or narrow "
                 "tools/style_matchers/RULE.query",
                 problems);
}

}  // namespace

std::optional<std::string> MarkedHit(std::string_view line) {
  static const absl::NoDestructor<RE2> kHit(
      R"(//\s*HIT(?:\s+([a-z][a-z0-9_-]*))?\s*$)");
  std::string check;
  if (!RE2::PartialMatch(line, *kHit, &check)) {
    return std::nullopt;
  }
  return check;
}

std::vector<std::string> FixtureProblems(
    std::span<const StyleFinding> findings,
    const absl::btree_map<std::string, std::string> &fixtures) {
  absl::btree_map<std::string, Reports> found;
  for (const StyleFinding &finding : findings) {
    found[finding.file].emplace(finding.line, finding.rule);
  }
  std::vector<std::string_view> rules = MatcherRules();
  std::vector<std::string> problems;
  for (const auto &[path, text] : fixtures) {
    Fixture fixture = FixtureOf(path);
    Reports marked = MarkedReports(text, fixture.rule);
    if (fixture.rule == "tidy") {
      AppendTidyProblems(path, fixture, found[path], marked, problems);
    } else if (absl::c_linear_search(rules, fixture.rule)) {
      AppendMatcherProblems(path, fixture, found[path], marked, problems);
    } else {
      problems.push_back(absl::StrCat(
          path, ": no matcher named ", fixture.rule,
          "; fix: name the fixture after a rule of "
          "tools/style/rule_fixes.cc, or add the rule there with its query"));
    }
  }
  return problems;
}

}  // namespace dcfs
