// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/rule_check.h"

#include <cstddef>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/types/span.h"
#include "tools/refusal.h"
#include "tools/rule_file.h"
#include "tools/rule_language.h"

namespace dcfs {
namespace {

constexpr std::string_view kBackground = "<!-- background -->";

// A rule file that is held to the language.
struct ConvertedRule {
  std::string path;
  std::string id;
  std::vector<std::string> exception_to;
  std::vector<RuleSentence> sentences;
};

bool IsSpace(char c) {
  return absl::ascii_isspace(static_cast<unsigned char>(c));
}

// Whether a list item starts at `i`.
bool IsItemMark(std::string_view text, size_t i) {
  return (i == 0 || text[i - 1] == '\n') &&
         absl::StartsWith(text.substr(i), "- ");
}

bool IsFullStop(std::string_view text, size_t i) {
  return text[i] == '.' && (i + 1 == text.size() || IsSpace(text[i + 1]));
}

// `status` without the trail of the places it passed through, which says
// nothing about the rule.
std::string What(const absl::Status &status) {
  return status.ToString(absl::StatusToStringMode::kWithNoExtraData);
}

Refusal Unreadable(std::string_view path, std::string_view what) {
  return {Phrase("rule file ", path, " ", what),
          Phrase("write its text in the rule language, or add the word "
                 "to the word list"),
          Rule("tools/rule_language.h")};
}

Refusal BadListEntry(std::string_view path, std::string_view what) {
  return {Phrase("unconverted rule file ", path, " ", what),
          Phrase("drop it from the list, which only shrinks"),
          Rule("tools/rule_check.h")};
}

// Reads the sentences of `file` into `rule`; the refusals are for those that
// cannot be read.
std::vector<Refusal> ParseSentences(const RuleFile &file, const WordList &words,
                                    ConvertedRule &rule) {
  std::vector<Refusal> refusals;
  for (const std::string &sentence : RuleSentences(file)) {
    absl::StatusOr<RuleSentence> parsed = ParseRuleSentence(sentence, words);
    if (parsed.ok()) {
      rule.sentences.push_back(*std::move(parsed));
    } else {
      refusals.push_back(Unreadable(
          rule.path,
          absl::StrCat("says '", sentence, "': ", What(parsed.status()))));
    }
  }
  if (rule.sentences.empty() && refusals.empty()) {
    refusals.push_back(
        Unreadable(rule.path, "has no text above its background"));
  }
  return refusals;
}

void CompareFiles(const ConvertedRule &first, const ConvertedRule &second,
                  const WordList &words, std::vector<Refusal> &refusals) {
  bool exception = absl::c_linear_search(first.exception_to, second.id) ||
                   absl::c_linear_search(second.exception_to, first.id);
  for (const RuleSentence &one : first.sentences) {
    for (const RuleSentence &other : second.sentences) {
      RuleRelation relation = CompareRules(one, other, words);
      if (relation == RuleRelation::kConflict && !exception) {
        refusals.emplace_back(
            Phrase("rule file ", first.path, " says '", one.text, "' and ",
                   second.path, " says '", other.text, "', a contradiction"),
            Phrase("correct one, or name the other rule in the exception_to "
                   "of the exception"),
            Rule("tools/rule_check.h"));
      }
      if (relation == RuleRelation::kRepeats ||
          CompareRules(other, one, words) == RuleRelation::kRepeats) {
        refusals.emplace_back(
            Phrase("rule file ", first.path, " says '", one.text, "' and ",
                   second.path, " says '", other.text,
                   "', and one follows from the other"),
            Phrase("keep the rule in one file, and link it from the other's "
                   "background"),
            Rule("tools/rule_check.h"));
      }
    }
  }
}

void CompareAll(absl::Span<const ConvertedRule> rules, const WordList &words,
                std::vector<Refusal> &refusals) {
  for (size_t i = 0; i < rules.size(); ++i) {
    for (const ConvertedRule &other : rules.subspan(i + 1)) {
      CompareFiles(rules[i], other, words, refusals);
    }
  }
}

}  // namespace

std::vector<std::string> SplitSentences(std::string_view text) {
  std::vector<std::string> sentences;
  std::string sentence;
  bool code = false;
  for (size_t i = 0; i < text.size(); ++i) {
    if (IsSpace(text[i]) || IsItemMark(text, i)) {
      if (!sentence.empty() && sentence.back() != ' ') sentence.push_back(' ');
      continue;
    }
    sentence.push_back(text[i]);
    if (text[i] == '`') code = !code;
    if (!code && IsFullStop(text, i)) {
      sentences.push_back(std::exchange(sentence, ""));
    }
  }
  absl::StripTrailingAsciiWhitespace(&sentence);
  if (!sentence.empty()) sentences.push_back(std::move(sentence));
  return sentences;
}

std::vector<std::string> RuleSentences(const RuleFile &file) {
  std::string_view body = file.body;
  return SplitSentences(body.substr(0, body.find(kBackground)));
}

absl::btree_set<std::string> PathList(std::string_view list) {
  absl::btree_set<std::string> paths;
  for (std::string_view line : absl::StrSplit(list, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (!line.empty() && line[0] != '#') paths.emplace(line);
  }
  return paths;
}

std::vector<Refusal> CheckRules(
    absl::Span<const RuleSource> files, const WordList &words,
    const absl::btree_set<std::string> &unconverted) {
  std::vector<Refusal> refusals;
  std::vector<ConvertedRule> rules;
  absl::btree_set<std::string> unseen = unconverted;
  for (const RuleSource &file : files) {
    bool listed = unseen.erase(file.path) > 0;
    absl::StatusOr<RuleFile> parsed = ParseRuleFile(file.contents);
    if (!parsed.ok()) {
      refusals.push_back(Unreadable(
          file.path, absl::StrCat("fails: ", What(parsed.status()))));
      continue;
    }
    if (parsed->values.contains("source")) {
      if (listed) {
        refusals.push_back(
            BadListEntry(file.path, "only points at another guide"));
      }
      continue;
    }

    ConvertedRule rule{.path = file.path,
                       .id = parsed->values["id"],
                       .exception_to = parsed->lists["exception_to"],
                       .sentences = {}};
    std::vector<Refusal> unreadable = ParseSentences(*parsed, words, rule);
    if (!listed) {
      absl::c_move(unreadable, std::back_inserter(refusals));
      rules.push_back(std::move(rule));
    } else if (unreadable.empty()) {
      refusals.push_back(BadListEntry(file.path, "is converted"));
    }
  }
  for (const std::string &path : unseen) {
    refusals.push_back(BadListEntry(path, "does not exist"));
  }

  CompareAll(rules, words, refusals);
  return refusals;
}

}  // namespace dcfs
