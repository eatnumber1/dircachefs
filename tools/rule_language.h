// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The language of the project's rules: a small part of English in which each
// sentence has one reading, so that a program can compare two rules.
//
// A sentence is
//
//   [When CLAUSE, | Before X, | After X,] [Only] NOUN MODAL VERB [NOUN] ...
//
// - MODAL is `must`, `must not`, `should`, `should not` or `may`;
// - `...` is any number of phrases, a preposition and a noun, and of states
//   (`durable`);
// - X is a clause or a noun. A clause is a noun and a verb that agrees with
//   it: `a gate fails`, `the cache does not hold the name`;
// - a noun is a term of the word list, a name in backticks, or such a name
//   and a term: `Status`, a `Backing` class. `no` may stand before it only in
//   a clause: `a kernel value that no package ships`;
// - `NOUN is [not] NOUN` defines a term.
//
// A phrase belongs to the verb before it, or to the subject if no verb came
// yet; `of` and `that` belong to the noun just before them. After `to`, a word
// that is both a verb and a term is the verb. Nothing else is open to choice,
// and any other sentence is refused. A list has `and` or `or`, not both.

#ifndef DCFS_TOOLS_RULE_LANGUAGE_H_
#define DCFS_TOOLS_RULE_LANGUAGE_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/types/span.h"

namespace dcfs {

// The words a rule may use, each with one meaning. A line of the list is one
// of these, or blank, or a comment that starts with `#`:
//
//   term cloud thread : agent   a noun, and the broader terms it is a kind of
//   verb push pushes            a verb, and its form after `it`
//   state durable               what a thing is, or how a thing is done
//   say checkout : clone        a word not to use, after the one to use
//
// A term is also a kind of the term it ends with: `failing test` of `test`.
class WordList {
 public:
  // An error is InvalidArgument and names the line.
  static absl::StatusOr<WordList> Parse(std::string_view text);

  // The number of tokens at the start of `tokens` that make the longest term
  // of the list, 0 if none does.
  size_t TermLength(absl::Span<const std::string> tokens) const;
  // `be` is a verb of every list.
  bool IsVerb(std::string_view word) const {
    return word == "be" || verbs_.contains(word);
  }
  // Whether `word` is the form a verb of the list has after `it`.
  bool IsVerbForm(std::string_view word) const {
    return verb_forms_.contains(word);
  }
  bool IsState(std::string_view word) const { return states_.contains(word); }
  // The word to use in place of `word`, if there is one.
  std::optional<std::string> Preferred(std::string_view word) const;

  // Whether each thing `narrow` names is one that `broad` names.
  bool IsKindOf(std::string_view narrow, std::string_view broad) const;

 private:
  WordList() = default;

  absl::Status AddTerm(std::string_view term, std::string_view kinds);
  absl::Status AddLine(std::string_view line);
  // Whether the lines, each in order by itself, are so together.
  absl::Status CheckReferences() const;

  absl::btree_map<std::string, std::vector<std::string>> terms_;
  absl::btree_set<std::string> verbs_;
  absl::btree_set<std::string> verb_forms_;
  absl::btree_set<std::string> states_;
  absl::btree_map<std::string, std::string> preferred_;
};

struct RuleNoun {
  std::string term;
  // What narrows the term: its `of` and `that`, and a subject's phrases.
  std::string qualifier;
  // Whether it speaks of every such thing (`each`, `any`).
  bool every = false;

  friend bool operator==(const RuleNoun &, const RuleNoun &) = default;
};

struct RulePhrase {
  std::string preposition;
  // Empty where a clause follows the preposition; `text` then holds it.
  std::vector<RuleNoun> nouns;
  // Whether `and` joins the nouns.
  bool all = false;
  std::string text;

  friend bool operator==(const RulePhrase &, const RulePhrase &) = default;
};

enum class RuleModal {
  kMust,
  kMustNot,
  kShould,
  kShouldNot,
  kMay,
  kOnlyMay,  // Only NOUN may VERB: nobody else may.
  kIs,       // a definition, which is compared with nothing
};

struct RuleSentence {
  std::string text;
  RuleModal modal = RuleModal::kIs;
  // Each combination of a subject, a verb and an object is ruled on, but a
  // duty that `or` joins is kept by one of them.
  std::vector<RuleNoun> subjects;
  std::vector<std::string> verbs;  // never joined by `and`
  std::vector<RuleNoun> objects;
  bool either_subject = false;  // whether `or` joins the subjects
  bool either_object = false;
  std::vector<RulePhrase> phrases;
  std::vector<std::string> states;
  // What stands before the first comma, or empty.
  std::string condition;
};

// Reads one sentence, with its full stop. An error is InvalidArgument and says
// which word the grammar or the word list has no place for.
absl::StatusOr<RuleSentence> ParseRuleSentence(std::string_view text,
                                               const WordList &words);

enum class RuleRelation {
  kNone,
  kConflict,  // no act keeps both, or one allows what the other forbids
  kRepeats,   // whoever keeps the second keeps the first, or a part of it
};

// How `first` stands to `second`. Only sentences that share a verb and terms
// of one kind are related: a rule in other words is not seen.
RuleRelation CompareRules(const RuleSentence &first, const RuleSentence &second,
                          const WordList &words);

}  // namespace dcfs

#endif  // DCFS_TOOLS_RULE_LANGUAGE_H_
