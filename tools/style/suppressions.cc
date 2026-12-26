// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/style/suppressions.h"

#include <cstddef>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "re2/re2.h"
#include "tools/style/cxx_text.h"

namespace dcfs {
namespace {

constexpr std::string_view kMatcherPrefix = "custom-";

// The rest of a comment's line after the word that silences clang-tidy for the
// line, the next one or a range.
const RE2 &Suppression() {
  static const absl::NoDestructor<RE2> kSuppression(
      R"(\bNOLINT(?:NEXTLINE|BEGIN)?\b([^\n]*))");
  return *kSuppression;
}

// Whether `line` is a comment that can hold the reason of a suppression below
// it.
bool IsReasonLine(std::string_view line) {
  line = absl::StripAsciiWhitespace(line);
  return (line.starts_with("//") || line.starts_with("/*") ||
          line.ends_with("*/")) &&
         !RE2::PartialMatch(line, Suppression()) && HasReason(line);
}

// The problem of the suppression whose word `rest` follows, whose line comes
// after `above`.
std::optional<std::string> ProblemOf(std::string_view rest,
                                     std::string_view above) {
  static const absl::NoDestructor<RE2> kChecks(
      R"(\(([a-z][a-z0-9-]*(?:\.[a-z0-9-]+)*)"
      R"((?:,\s*[a-z][a-z0-9-]*(?:\.[a-z0-9-]+)*)*)\)(.*))");
  std::string checks;
  std::string reason;
  if (!RE2::FullMatch(absl::StripAsciiWhitespace(rest), *kChecks, &checks,
                      &reason)) {
    return "NOLINT must name its check(s) in parentheses, e.g. "
           "NOLINT(misc-no-recursion)";
  }
  std::vector<std::string_view> matchers;
  for (std::string_view check : absl::StrSplit(checks, ',')) {
    check = absl::StripAsciiWhitespace(check);
    if (check.starts_with(kMatcherPrefix)) {
      matchers.push_back(check);
    }
  }
  if (!matchers.empty()) {
    return absl::StrCat(
        "NOLINT(", absl::StrJoin(matchers, ", "),
        ") silences a custom check, a matcher of tools/style_matchers; the "
        "matchers have no suppression: change the code so that the matcher "
        "does not report it, or narrow its .query file");
  }
  if (!HasReason(reason) && !IsReasonLine(above)) {
    return "NOLINT needs a reason on the same line after the check names, or "
           "in the comment directly above";
  }
  return std::nullopt;
}

}  // namespace

bool HasReason(std::string_view text) {
  constexpr ptrdiff_t kFewestWords = 3;
  static const absl::NoDestructor<RE2> kNoise(R"(/\*|\*/|//|[\\:;,.\-])");
  std::string words(text);
  RE2::GlobalReplace(&words, *kNoise, " ");
  std::vector<std::string_view> found =
      absl::StrSplit(words, absl::ByAnyChar(" \t\r\n\v\f"), absl::SkipEmpty());
  return std::ssize(found) >= kFewestWords;
}

std::vector<std::string> SuppressionProblems(std::string_view path,
                                             std::string_view text) {
  std::vector<std::string_view> lines = absl::StrSplit(text, '\n');
  std::vector<std::string> problems;
  for (const CxxComment &comment : CxxComments(text)) {
    int number = comment.line;
    for (std::string_view line : absl::StrSplit(comment.text, '\n')) {
      std::string_view above =
          number > 1 ? lines[static_cast<size_t>(number) - 2] : "";
      std::string rest;
      if (RE2::PartialMatch(line, Suppression(), &rest)) {
        std::optional<std::string> problem = ProblemOf(rest, above);
        if (problem.has_value()) {
          problems.push_back(absl::StrCat(path, ":", number, ": ", *problem));
        }
      }
      ++number;
    }
  }
  return problems;
}

std::vector<std::string> DenialProblems(std::string_view config) {
  static const absl::NoDestructor<RE2> kChecks(
      R"((?ms)^Checks:\s*(?:>-?\s*)?'?(.*?)'?\s*^\w)");
  static const absl::NoDestructor<RE2> kReason(
      R"(#\s+([a-z][a-z0-9-]*): \S.*)");
  std::string checks;
  if (!RE2::PartialMatch(config, *kChecks, &checks)) {
    return {".clang-tidy has no Checks"};
  }
  std::vector<std::string> reasoned;
  for (std::string_view line : absl::StrSplit(config, '\n')) {
    std::string check;
    if (RE2::FullMatch(line, *kReason, &check)) {
      reasoned.push_back(check);
    }
  }
  static const absl::NoDestructor<RE2> kDenied(
      R"(-(custom-.*|[a-z][a-z0-9-]*))");
  std::vector<std::string> problems;
  for (std::string_view entry :
       absl::StrSplit(checks, absl::ByAnyChar(", \t\n"), absl::SkipEmpty())) {
    std::string check;
    if (!RE2::FullMatch(entry, *kDenied, &check)) {
      continue;
    }
    if (check.starts_with(kMatcherPrefix)) {
      problems.push_back(absl::StrCat(
          ".clang-tidy denies ", check,
          ", a custom check: the matchers of tools/style_matchers cannot be "
          "switched off there; fix: take it out of Checks"));
    } else if (!absl::c_linear_search(reasoned, check)) {
      problems.push_back(absl::StrCat(".clang-tidy denies ", check,
                                      " with no `#   ", check,
                                      ": reason` line"));
    }
  }
  return problems;
}

}  // namespace dcfs
