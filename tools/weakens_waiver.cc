// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/weakens_waiver.h"

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/time/civil_time.h"
#include "tools/weakens.h"

namespace dcfs {
namespace {

// How each reason that waives a lost test begins (WaiverProblem).
constexpr auto kWaiverForms = std::to_array<std::string_view>(
    {"moved to ", "subsumed by ", "subject deleted: ", "russ "});

// The digits of a date: year, month, day.
constexpr std::array<size_t, 3> kDateWidths = {4, 2, 2};

// Whether `date` is YYYY-MM-DD and a day of the calendar.
bool IsRealDate(std::string_view date) {
  std::vector<std::string_view> parts = absl::StrSplit(date, '-');
  if (parts.size() != kDateWidths.size()) return false;
  std::array<int, kDateWidths.size()> numbers = {};
  for (size_t n = 0; n < parts.size(); ++n) {
    if (parts[n].size() != kDateWidths[n]) return false;
    for (char c : parts[n]) {
      if (!absl::ascii_isdigit(static_cast<unsigned char>(c))) return false;
      constexpr int kBase = 10;
      numbers.at(n) = (numbers.at(n) * kBase) + (c - '0');
    }
  }
  // CivilDay normalizes a date that is none (the 30th of February), into
  // another month.
  absl::CivilDay day(numbers.at(0), numbers.at(1), numbers.at(2));
  return day.year() == numbers.at(0) && day.month() == numbers.at(1);
}

}  // namespace

bool IsLabel(std::string_view word) {
  if (!absl::StartsWith(word, "//")) return false;
  size_t colon = word.find(':');
  return colon != std::string_view::npos && colon + 1 < word.size() &&
         word.find(':', colon + 1) == std::string_view::npos &&
         word.find_first_of(", \t") == std::string_view::npos;
}

NamedInReason NamedWord(std::string_view rest) {
  rest = absl::StripAsciiWhitespace(rest);
  size_t end = rest.find_first_of(" \t");
  std::string_view word = rest.substr(0, end);
  bool more = end != std::string_view::npos;
  bool comma = absl::ConsumeSuffix(&word, ",");
  return {.word = word,
          .well_formed =
              !word.empty() && (comma || !more) && !absl::EndsWith(word, ".")};
}

std::optional<ParsedWeakens> ParseWeakensEntry(std::string_view text) {
  std::vector<std::string_view> words =
      absl::StrSplit(text, absl::ByAnyChar(" \t"), absl::SkipEmpty());
  ParsedWeakens parsed;
  size_t at = 0;
  bool ended = false;
  for (; at < words.size() && !ended; ++at) {
    std::string_view word = words[at];
    if (!absl::StartsWith(word, "//")) return std::nullopt;
    bool before_a_label =
        at + 1 < words.size() && absl::StartsWith(words[at + 1], "//");
    ended = absl::ConsumeSuffix(&word, ":");
    // A label ends with the colon, or goes on with a comma or a label next.
    if (!ended && !absl::ConsumeSuffix(&word, ",") && !before_a_label) {
      return std::nullopt;
    }
    if (!IsLabel(word)) return std::nullopt;
    parsed.labels.emplace_back(word);
  }
  if (!ended || at >= words.size()) return std::nullopt;
  parsed.reason = absl::StrJoin(words.begin() + static_cast<std::ptrdiff_t>(at),
                                words.end(), " ");
  return parsed;
}

std::string MovedFormProblem(std::string_view form, std::string_view rest) {
  NamedInReason x = NamedWord(rest);
  if (x.well_formed && IsLabel(x.word)) return "";
  return absl::StrCat("`", form,
                      "` takes one label of a test, then `, WHY` or nothing, "
                      "not even a full stop");
}

std::string DeletedFormProblem(std::string_view rest) {
  NamedInReason path = NamedWord(rest);
  if (!path.well_formed) {
    return "`subject deleted: ` takes one path, then `, WHY` or nothing, not "
           "even a full stop";
  }
  if (IsTestFile(path.word)) {
    return absl::StrCat(path.word, " is the test, not what it tests");
  }
  return "";
}

std::string RussProblem(std::string_view rest, std::string_view date) {
  size_t colon = rest.find(": ");
  std::string_view when =
      rest.substr(0, colon == std::string_view::npos ? 0 : colon);
  if (!IsRealDate(when)) {
    return "`russ ` takes a real date YYYY-MM-DD and a colon";
  }
  if (when > date) {
    return absl::StrCat("the date ", when, " is after the commit's, ", date);
  }
  std::string_view words = rest.substr(colon + 2);
  if (words.size() < 2 || words.front() != '"' || words.back() != '"') {
    return "russ's words go in double quotes after the date";
  }
  if (absl::StripAsciiWhitespace(words.substr(1, words.size() - 2)).empty()) {
    return "russ's words are empty";
  }
  return "";
}

namespace {

// What the words of `reason` alone show to be wrong with it as a waiver: empty
// when nothing is, nothing when they are not surely a waiver's.
std::optional<std::string> WaiverFormProblem(std::string_view reason,
                                             std::string_view date) {
  for (std::string_view form : {"moved to ", "subsumed by "}) {
    std::string_view rest = reason;
    if (!absl::ConsumePrefix(&rest, form)) continue;
    if (!absl::StartsWith(rest, "//")) return std::nullopt;
    return MovedFormProblem(form, rest);
  }
  std::string_view rest = reason;
  if (absl::ConsumePrefix(&rest, "subject deleted: ")) {
    return DeletedFormProblem(rest);
  }
  // A year, so no prose about what russ said.
  if (absl::StartsWith(rest, "russ 2")) {
    absl::ConsumePrefix(&rest, "russ ");
    return RussProblem(rest, date);
  }
  return std::nullopt;
}

}  // namespace

bool MisplacedWaiver(std::string_view text) {
  if (ParseWeakensEntry(text).has_value()) return false;
  std::vector<std::string_view> words =
      absl::StrSplit(text, ' ', absl::SkipEmpty());
  for (size_t at = 0; at < words.size(); ++at) {
    std::string_view word = words[at];
    if (!absl::ConsumeSuffix(&word, ":") || !IsLabel(word)) continue;
    std::string reason = absl::StrJoin(
        words.begin() + static_cast<std::ptrdiff_t>(at) + 1, words.end(), " ");
    if (absl::c_any_of(kWaiverForms, [&reason](std::string_view form) {
          return absl::StartsWith(reason, form);
        })) {
      return true;
    }
  }
  return false;
}

std::vector<UnusableWaiver> UnusableWaivers(
    const std::vector<WeakensEntry> &entries) {
  std::vector<UnusableWaiver> unusable;
  std::vector<std::pair<UnusableWaiver, std::vector<std::string>>> wrong;
  absl::btree_set<std::string> soundly_named;
  for (size_t n = 0; n < entries.size(); ++n) {
    std::optional<ParsedWeakens> parsed = ParseWeakensEntry(entries[n].text);
    if (!parsed.has_value()) {
      if (MisplacedWaiver(entries[n].text)) {
        unusable.push_back(
            {.entry = n, .problem = "its label does not come first"});
      }
      continue;
    }
    std::optional<std::string> problem =
        WaiverFormProblem(parsed->reason, entries[n].date);
    if (!problem.has_value()) continue;
    if (problem->empty()) {
      soundly_named.insert(parsed->labels.begin(), parsed->labels.end());
    } else {
      wrong.emplace_back(UnusableWaiver{.entry = n, .problem = *problem},
                         parsed->labels);
    }
  }
  for (const auto &[waiver, labels] : wrong) {
    if (!absl::c_all_of(labels, [&](const std::string &label) {
          return soundly_named.contains(label);
        })) {
      unusable.push_back(waiver);
    }
  }
  absl::c_sort(unusable, [](const UnusableWaiver &a, const UnusableWaiver &b) {
    return a.entry < b.entry;
  });
  return unusable;
}

std::string_view WaiverGrammar() {
  return "a `Weakens:` entry in the final paragraph of a commit of the range "
         "waives it, naming its label and giving ONE reason: "
         "`Weakens: //a:t: moved to //x:t[, WHY]` or `subsumed by //x:t[, "
         "WHY]` (//x:t is in the run set at TIP); `Weakens: //a:t: subject "
         "deleted: PATH[, WHY]` (PATH exists at BASE and not at TIP, and is "
         "no test: not what the lost test itself names); "
         "`Weakens: //a:t: russ YYYY-MM-DD: \"his words\"` (a real date, not "
         "after the commit's; the third means asking russ first and quoting "
         "the answer). Several labels with one reason: the labels one to a "
         "continuation line, each but the last ended by a comma, the reason "
         "once at the end after the last label's colon. Night-only, `manual`, "
         "incompatible and filtered all count as no longer run";
}

}  // namespace dcfs
