// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/helpers/helper.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"

namespace dcfs {
namespace {

// The fields of a helper's line.
constexpr size_t kHeader = 0;
constexpr size_t kLine = 1;
constexpr size_t kName = 2;
constexpr size_t kSignature = 3;
constexpr size_t kSummary = 4;
constexpr size_t kTarget = 5;
constexpr size_t kFields = 6;

// chosen: what a word counts for by where it is.
constexpr double kInName = 3;
constexpr double kInSummary = 2;
constexpr double kInRest = 1;

// chosen: enough to see that nothing fits, in about 600 tokens.
constexpr size_t kMostFound = 10;

// chosen: about two lines of a comment.
constexpr size_t kLongestSummary = 160;

// Words that say nothing of what a helper does.
constexpr std::string_view kIgnored[] = {
    "an", "and", "for", "is", "it", "its", "of", "or", "that", "the", "with"};

// `word` without the first of `endings` that it has, if enough is left of it.
std::string_view WithoutEnding(std::string_view word,
                               std::span<const std::string_view> endings) {
  constexpr size_t kShortest = 3;
  for (std::string_view ending : endings) {
    if (word.size() >= ending.size() + kShortest && word.ends_with(ending)) {
      return word.substr(0, word.size() - ending.size());
    }
  }
  return word;
}

// `word` without the ending of a plural and then that of a verb's form, so that
// "strings" and "string" are the same.
std::string_view Stem(std::string_view word) {
  constexpr std::string_view kPlural[] = {"ies", "s"};
  constexpr std::string_view kVerb[] = {"ing", "ed", "e", "y"};
  if (!word.ends_with("ss")) word = WithoutEnding(word, kPlural);
  return WithoutEnding(word, kVerb);
}

// Whether a word begins at `i`, in the middle of letters and digits: at the N
// of "readName" and of "FDName".
bool BeginsWord(std::string_view text, size_t i) {
  if (!absl::ascii_isupper(static_cast<unsigned char>(text[i]))) return false;
  return !absl::ascii_isupper(static_cast<unsigned char>(text[i - 1])) ||
         (i + 1 < text.size() &&
          absl::ascii_islower(static_cast<unsigned char>(text[i + 1])));
}

// What each word of a helper counts for.
absl::flat_hash_map<std::string, double> Weights(const Helper &helper) {
  absl::flat_hash_map<std::string, double> weights;
  auto add = [&weights](std::string_view text, double weight) {
    for (std::string &word : SearchWords(text)) {
      weights.try_emplace(std::move(word), weight);
    }
  };
  add(helper.name, kInName);
  add(helper.summary, kInSummary);
  add(helper.signature, kInRest);
  add(helper.header, kInRest);
  return weights;
}

// The helpers as a person reads them.
std::string ShowHelpers(std::span<const Helper> helpers) {
  std::string text;
  for (const Helper &helper : helpers) {
    absl::StrAppend(&text, helper.name, "  ", helper.header, ":", helper.line,
                    "  ", helper.target, "\n  ", helper.signature, "\n");
    if (!helper.summary.empty()) {
      std::string_view summary = helper.summary;
      bool cut = summary.size() > kLongestSummary;
      if (cut) summary = summary.substr(0, summary.rfind(' ', kLongestSummary));
      absl::StrAppend(&text, "  ", summary, cut ? " ..." : "", "\n");
    }
  }
  return text;
}

}  // namespace

std::string FormatHelpers(std::span<const Helper> helpers) {
  std::string text;
  for (const Helper &helper : helpers) {
    absl::StrAppend(&text, helper.header, "\t", helper.line, "\t", helper.name,
                    "\t", helper.signature, "\t", helper.summary, "\t",
                    helper.target, "\n");
  }
  return text;
}

absl::StatusOr<Helper> ParseHelper(std::string_view line) {
  std::vector<std::string> fields = absl::StrSplit(line, '\t');
  Helper helper;
  if (fields.size() != kFields ||
      !absl::SimpleAtoi(fields[kLine], &helper.line)) {
    return InvalidArgumentErrorBuilder() << "not a helper: " << line;
  }
  helper.header = std::move(fields[kHeader]);
  helper.name = std::move(fields[kName]);
  helper.signature = std::move(fields[kSignature]);
  helper.summary = std::move(fields[kSummary]);
  helper.target = std::move(fields[kTarget]);
  return helper;
}

std::vector<std::string> SearchWords(std::string_view text) {
  std::vector<std::string> words;
  std::string word;
  auto end_word = [&words, &word] {
    if (!word.empty()) words.emplace_back(Stem(word));
    word.clear();
  };
  for (size_t i = 0; i < text.size(); ++i) {
    auto c = static_cast<unsigned char>(text[i]);
    if (!absl::ascii_isalnum(c)) {
      end_word();
      continue;
    }
    if (i > 0 && BeginsWord(text, i)) end_word();
    word.push_back(absl::ascii_tolower(c));
  }
  end_word();
  return words;
}

std::vector<Helper> FindHelpers(std::span<const Helper> helpers,
                                std::string_view query, size_t most) {
  std::vector<absl::flat_hash_map<std::string, double>> weights;
  weights.reserve(helpers.size());
  absl::c_transform(helpers, std::back_inserter(weights), Weights);

  struct Match {
    double score = 0;
    size_t helper = 0;
  };
  std::vector<Match> matches;
  matches.reserve(helpers.size());
  for (size_t i = 0; i < helpers.size(); ++i) matches.push_back({.helper = i});
  std::vector<std::string> words = SearchWords(query);
  // A letter alone is an article, or a name that says nothing.
  std::erase_if(words, [](const std::string &word) {
    return word.size() < 2 || absl::c_contains(kIgnored, word);
  });
  absl::c_sort(words);
  words.erase(std::ranges::unique(words).begin(), words.end());
  for (const std::string &word : words) {
    auto have = static_cast<double>(absl::c_count_if(
        weights, [&word](const auto &of) { return of.contains(word); }));
    for (Match &match : matches) {
      const auto &of = weights[match.helper];
      auto it = of.find(word);
      if (it == of.end()) continue;
      // The inverse document frequency; the 1 keeps a word that every helper
      // has from counting for nothing.
      match.score += it->second *
                     std::log(1 + (static_cast<double>(helpers.size()) / have));
    }
  }
  std::erase_if(matches, [](const Match &match) { return match.score <= 0; });
  std::ranges::stable_sort(matches, std::greater<>(), &Match::score);
  if (matches.size() > most) matches.resize(most);

  std::vector<Helper> found;
  found.reserve(matches.size());
  for (const Match &match : matches) found.push_back(helpers[match.helper]);
  return found;
}

absl::StatusOr<std::string> AnswerHelpers(
    std::span<const std::string_view> catalogue,
    std::span<const std::string> args) {
  bool search = args.size() >= 2 && args[0] == "search";
  bool header = args.size() == 2 && args[0] == "header";
  if (!search && !header) {
    return InvalidArgumentErrorBuilder()
           << "usage: helpers search TEXT... | helpers header PATH";
  }
  std::vector<Helper> helpers;
  helpers.reserve(catalogue.size());
  for (std::string_view line : catalogue) {
    ASSIGN_OR_RETURN(helpers.emplace_back(), ParseHelper(line));
  }
  if (header) {
    std::erase_if(helpers, [&args](const Helper &helper) {
      return helper.header != args[1];
    });
    if (helpers.empty()) {
      return NotFoundErrorBuilder()
             << "no header of the catalogue is " << args[1];
    }
    return ShowHelpers(helpers);
  }
  std::string query = absl::StrJoin(args.subspan(1), " ");
  std::vector<Helper> found = FindHelpers(helpers, query, kMostFound);
  if (found.empty()) {
    return absl::StrCat("no helper has a word of: ", query, "\n");
  }
  return ShowHelpers(found);
}

}  // namespace dcfs
