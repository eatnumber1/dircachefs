// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/rule_language.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/types/span.h"
#include "bedrock/status.h"

namespace dcfs {
namespace {

constexpr std::array<std::string_view, 24> kPrepositions = {
    "about", "after",  "against", "as",     "at",      "before",
    "by",    "during", "for",     "from",   "in",      "inside",
    "into",  "on",     "outside", "over",   "through", "to",
    "under", "until",  "with",    "within", "without", "instead of"};

constexpr std::array<std::string_view, 6> kDeterminers = {"a",    "an", "any",
                                                          "each", "no", "the"};

// What ends a clause: the comma of a condition, or the verb of the sentence
// after a subject's `that`.
constexpr std::array<std::string_view, 5> kClauseEnds = {",", "is", "may",
                                                         "must", "should"};

// The grammar's own words, which no word list may define again.
constexpr std::array<std::string_view, 15> kGrammarWords = {
    "and", "be",   "does", "is",     "may",  "must", "never",  "not",
    "of",  "only", "or",   "should", "that", "when", "whether"};

template <size_t kSize>
bool Contains(const std::array<std::string_view, kSize> &words,
              std::string_view word) {
  return std::ranges::find(words, word) != words.end();
}

bool IsReserved(std::string_view word) {
  return Contains(kPrepositions, word) || Contains(kDeterminers, word) ||
         Contains(kGrammarWords, word);
}

bool IsCode(std::string_view token) { return absl::StartsWith(token, "`"); }

// The words, names in backticks and commas of `text`. `instead of` is one
// token.
absl::StatusOr<std::vector<std::string>> Tokens(std::string_view text) {
  std::vector<std::string> tokens;
  while (true) {
    text = absl::StripLeadingAsciiWhitespace(text);
    if (text.empty()) return tokens;
    size_t length = 1;
    if (text[0] == '`') {
      length = text.find('`', 1);
      if (length == std::string_view::npos) {
        return InvalidArgumentErrorBuilder()
               << "has a backtick with no partner";
      }
      ++length;
    } else if (text[0] != ',') {
      length = std::min(text.find_first_of(" \t\n,`"), text.size());
    }
    std::string_view token = text.substr(0, length);
    if (token == "of" && !tokens.empty() && tokens.back() == "instead") {
      tokens.back() = "instead of";
    } else {
      tokens.emplace_back(token);
    }
    text.remove_prefix(length);
  }
}

class Parser {
 public:
  Parser(std::vector<std::string> tokens, const WordList &words)
      : tokens_(std::move(tokens)), words_(words) {}

  absl::StatusOr<RuleSentence> Sentence();

 private:
  std::string_view Peek(size_t ahead = 0) const {
    return next_ + ahead < tokens_.size() ? tokens_[next_ + ahead]
                                          : std::string_view();
  }
  bool Consume(std::string_view token) {
    if (Peek() != token) return false;
    ++next_;
    return true;
  }
  // The tokens from `begin` up to the next one, as text.
  std::string TextSince(size_t begin) const {
    return absl::StrJoin(absl::MakeSpan(tokens_).subspan(begin, next_ - begin),
                         " ");
  }
  // The error for a token that is not the `wanted` one.
  absl::Status Unexpected(std::string_view wanted) const;

  bool AtFiniteVerb() const {
    return Peek() == "is" || Peek() == "does" || Peek() == "never" ||
           words_.IsVerbForm(Peek());
  }

  absl::StatusOr<RuleNoun> Noun();
  // Nouns joined by `and` and `or`, and by commas where `commas` allows them:
  // in a condition the comma is its end.
  absl::StatusOr<std::vector<RuleNoun>> Nouns(bool commas);
  // A verb that agrees with the noun before it, and then what follows it.
  absl::Status FiniteVerb();
  absl::Status FiniteVerbPhrase();
  absl::Status Clause();
  absl::StatusOr<RulePhrase> Phrase(bool commas);
  bool AtPhrase() const {
    return Contains(kPrepositions, Peek()) || Peek() == "whether" ||
           (Peek() == "only" && Contains(kPrepositions, Peek(1)));
  }
  // One state or more: `present, absent or unknown`.
  void States(RuleSentence &sentence);
  // What follows a verb.
  absl::Status Complement(RuleSentence &sentence);
  absl::StatusOr<RuleModal> Modal(bool only);
  // The parts of a sentence, in order; each adds what it reads to `sentence`.
  absl::Status Condition(RuleSentence &sentence);
  absl::Status Subjects(RuleSentence &sentence);
  absl::Status Verbs(RuleSentence &sentence);

  std::vector<std::string> tokens_;
  const WordList &words_;
  size_t next_ = 0;
};

absl::Status Parser::Unexpected(std::string_view wanted) const {
  if (Peek().empty()) {
    return InvalidArgumentErrorBuilder()
           << "ends where " << wanted << " should follow";
  }
  std::string message =
      absl::StrCat("has '", Peek(), "' where ", wanted, " should stand");
  if (std::optional<std::string> preferred = words_.Preferred(Peek());
      preferred.has_value()) {
    absl::StrAppend(&message, "; say '", *preferred, "'");
  }
  return InvalidArgumentErrorBuilder() << message;
}

// NOLINTBEGIN(misc-no-recursion): each level takes a token, so the depth is at
// most the number of words of one sentence.
absl::StatusOr<RuleNoun> Parser::Noun() {
  RuleNoun noun;
  if (Contains(kDeterminers, Peek())) {
    noun.every = Peek() == "each" || Peek() == "any";
    ++next_;
  }

  size_t begin = next_;
  if (IsCode(Peek())) ++next_;
  next_ += words_.TermLength(absl::MakeSpan(tokens_).subspan(next_));
  if (next_ == begin) return Unexpected("a term of the word list");
  noun.term = TextSince(begin);

  size_t qualifier = next_;
  if (Consume("of")) RETURN_IF_ERROR(Noun().status());
  if (Consume("that")) {
    if (!AtFiniteVerb()) {
      Consume("only");
      RETURN_IF_ERROR(Noun().status());
    }
    RETURN_IF_ERROR(FiniteVerbPhrase());
  }
  noun.qualifier = TextSince(qualifier);
  return noun;
}

absl::StatusOr<std::vector<RuleNoun>> Parser::Nouns(bool commas) {
  std::vector<RuleNoun> nouns;
  while (true) {
    // `must contain no timer` would be a second way to say `must not`.
    if (Peek() == "no") return Unexpected("a noun that is not denied");
    ASSIGN_OR_RETURN(RuleNoun noun, Noun());
    nouns.push_back(std::move(noun));
    bool comma = commas && Consume(",");
    if (!Consume("and") && !Consume("or") && !comma) return nouns;
  }
}

absl::Status Parser::FiniteVerb() {
  if (Consume("is")) {
    Consume("not");
    return absl::OkStatus();
  }
  if (Consume("does")) {
    if (!Consume("not")) return Unexpected("'not'");
    if (!words_.IsVerb(Peek())) return Unexpected("a verb of the word list");
  } else {
    Consume("never");
    if (!words_.IsVerbForm(Peek())) {
      return Unexpected("a verb of the word list");
    }
  }
  ++next_;
  return absl::OkStatus();
}

absl::Status Parser::FiniteVerbPhrase() {
  RETURN_IF_ERROR(FiniteVerb());
  // A comma ends the clause, so its nouns are joined by `and` and `or` alone.
  while (!Peek().empty() && !Contains(kClauseEnds, Peek())) {
    if (AtPhrase()) {
      RETURN_IF_ERROR(Phrase(/*commas=*/false).status());
    } else if (words_.IsState(Peek()) || Peek() == "and" || Peek() == "or") {
      ++next_;
    } else {
      RETURN_IF_ERROR(Noun().status());
    }
  }
  return absl::OkStatus();
}

absl::Status Parser::Clause() {
  Consume("only");
  RETURN_IF_ERROR(Noun().status());
  return FiniteVerbPhrase();
}

absl::StatusOr<RulePhrase> Parser::Phrase(bool commas) {
  size_t begin = next_;
  Consume("only");
  bool clause_only = Peek() == "whether";
  bool infinitive = Peek() == "to" && words_.IsVerb(Peek(1));
  bool clause_too =
      Peek() == "before" || Peek() == "after" || Peek() == "until";
  ++next_;
  RulePhrase phrase;
  phrase.preposition = TextSince(begin);
  if (clause_only) {
    RETURN_IF_ERROR(Clause());
  } else if (infinitive) {
    ++next_;
    RuleSentence rest;
    RETURN_IF_ERROR(Complement(rest));
  } else {
    ASSIGN_OR_RETURN(phrase.nouns, Nouns(commas));
    if (clause_too && AtFiniteVerb()) {
      RETURN_IF_ERROR(FiniteVerbPhrase());
      phrase.nouns.clear();
    }
  }
  phrase.text = TextSince(begin);
  return phrase;
}

void Parser::States(RuleSentence &sentence) {
  size_t end = next_;
  while (words_.IsState(Peek())) {
    sentence.states.emplace_back(Peek());
    ++next_;
    end = next_;
    Consume(",");
    Consume("or");
  }
  // What was no joint of two states is for the complement to refuse.
  next_ = end;
}

absl::Status Parser::Complement(RuleSentence &sentence) {
  while (!Peek().empty()) {
    if (AtPhrase()) {
      ASSIGN_OR_RETURN(RulePhrase phrase, Phrase(/*commas=*/true));
      sentence.phrases.push_back(std::move(phrase));
    } else if (words_.IsState(Peek())) {
      States(sentence);
    } else if (sentence.objects.empty()) {
      ASSIGN_OR_RETURN(sentence.objects, Nouns(/*commas=*/true));
    } else {
      return Unexpected("a preposition, a state or the end");
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<RuleModal> Parser::Modal(bool only) {
  if (only) {
    if (!Consume("may")) return Unexpected("'may', after 'Only',");
    return RuleModal::kOnlyMay;
  }
  if (Consume("may")) return RuleModal::kMay;
  if (Consume("must")) {
    return Consume("not") ? RuleModal::kMustNot : RuleModal::kMust;
  }
  if (Consume("should")) {
    return Consume("not") ? RuleModal::kShouldNot : RuleModal::kShould;
  }
  return Unexpected("'must', 'should', 'may' or 'is'");
}

absl::Status Parser::Condition(RuleSentence &sentence) {
  if (Consume("when")) {
    RETURN_IF_ERROR(Clause());
  } else if (Consume("before") || Consume("after")) {
    RETURN_IF_ERROR(Noun().status());
    if (AtFiniteVerb()) RETURN_IF_ERROR(FiniteVerbPhrase());
  } else {
    return absl::OkStatus();
  }
  sentence.condition = TextSince(0);
  return Consume(",") ? absl::OkStatus() : Unexpected("a comma");
}

absl::Status Parser::Subjects(RuleSentence &sentence) {
  ASSIGN_OR_RETURN(sentence.subjects, Nouns(/*commas=*/true));
  size_t begin = next_;
  while (AtPhrase()) {
    RETURN_IF_ERROR(Phrase(/*commas=*/true).status());
  }
  if (next_ == begin) return absl::OkStatus();
  for (RuleNoun &subject : sentence.subjects) {
    absl::StrAppend(&subject.qualifier, subject.qualifier.empty() ? "" : " ",
                    TextSince(begin));
  }
  return absl::OkStatus();
}

absl::Status Parser::Verbs(RuleSentence &sentence) {
  // A state may stand before the verb: `must first write`.
  while (words_.IsState(Peek())) {
    sentence.states.emplace_back(Peek());
    ++next_;
  }
  while (words_.IsVerb(Peek())) {
    sentence.verbs.emplace_back(Peek());
    ++next_;
    // `print, log or send`: a verb after a comma or an `or`. Anything else
    // that stands there is for the complement to refuse.
    size_t joint = next_;
    Consume(",");
    Consume("or");
    if (next_ == joint || !words_.IsVerb(Peek())) {
      next_ = joint;
      return absl::OkStatus();
    }
  }
  return Unexpected("a verb of the word list");
}

absl::StatusOr<RuleSentence> Parser::Sentence() {
  RuleSentence sentence;
  RETURN_IF_ERROR(Condition(sentence));
  bool only = Consume("only");
  RETURN_IF_ERROR(Subjects(sentence));
  if (!only && Consume("is")) {
    Consume("not");
  } else {
    ASSIGN_OR_RETURN(sentence.modal, Modal(only));
    RETURN_IF_ERROR(Verbs(sentence));
  }
  RETURN_IF_ERROR(Complement(sentence));
  return sentence;
}

// NOLINTEND(misc-no-recursion)

// One combination of what a sentence rules on.
struct Act {
  const RuleSentence &sentence;
  const RuleNoun &subject;
  std::string_view verb;
  const RuleNoun *absl_nullable object;  // null if the sentence names none
};

std::vector<Act> Acts(const RuleSentence &sentence) {
  std::vector<Act> acts;
  for (const RuleNoun &subject : sentence.subjects) {
    for (const std::string &verb : sentence.verbs) {
      if (sentence.objects.empty()) {
        acts.push_back({.sentence = sentence,
                        .subject = subject,
                        .verb = verb,
                        .object = nullptr});
      }
      for (const RuleNoun &object : sentence.objects) {
        acts.push_back({.sentence = sentence,
                        .subject = subject,
                        .verb = verb,
                        .object = &object});
      }
    }
  }
  return acts;
}

bool Within(const RuleNoun &narrow, const RuleNoun &broad,
            const WordList &words) {
  return words.IsKindOf(narrow.term, broad.term) &&
         (broad.qualifier.empty() || broad.qualifier == narrow.qualifier);
}

bool ObjectWithin(const Act &narrow, const Act &broad, const WordList &words) {
  if (broad.object == nullptr) return true;
  return narrow.object != nullptr &&
         Within(*narrow.object, *broad.object, words);
}

bool PhraseWithin(const RulePhrase &narrow, const RulePhrase &broad,
                  const WordList &words) {
  if (narrow.text == broad.text) return true;
  if (narrow.preposition != broad.preposition || narrow.nouns.empty()) {
    return false;
  }
  return std::ranges::all_of(narrow.nouns, [&](const RuleNoun &noun) {
    return std::ranges::any_of(broad.nouns, [&](const RuleNoun &other) {
      return Within(noun, other, words);
    });
  });
}

// Whether what narrows `broad`, apart from its subject and object, narrows
// `narrow` too.
bool RestWithin(const RuleSentence &narrow, const RuleSentence &broad,
                const WordList &words) {
  if (!broad.condition.empty() && broad.condition != narrow.condition) {
    return false;
  }
  if (!broad.states.empty() && broad.states != narrow.states) return false;
  return std::ranges::all_of(broad.phrases, [&](const RulePhrase &phrase) {
    return std::ranges::any_of(narrow.phrases, [&](const RulePhrase &other) {
      return PhraseWithin(other, phrase, words);
    });
  });
}

bool Forbids(RuleModal modal) {
  return modal == RuleModal::kMustNot || modal == RuleModal::kShouldNot;
}

// Whether `allowed` is, or includes, what `banned` forbids.
bool Conflicts(const Act &allowed, const Act &banned, const WordList &words) {
  const RuleSentence &rule = allowed.sentence;
  const RuleSentence &ban = banned.sentence;
  if (Forbids(rule.modal)) return false;
  bool act_within =
      ObjectWithin(allowed, banned, words) && RestWithin(rule, ban, words);

  if (ban.modal == RuleModal::kOnlyMay) {
    // Two rules may leave an act to a group and to a member of it.
    bool member = rule.modal == RuleModal::kOnlyMay &&
                  Within(banned.subject, allowed.subject, words);
    return act_within && !member &&
           !Within(allowed.subject, banned.subject, words);
  }
  if (!Forbids(ban.modal)) return false;
  if (act_within && Within(allowed.subject, banned.subject, words)) return true;
  // A duty towards each thing of a kind meets a ban on some of them.
  return rule.modal == RuleModal::kMust && allowed.object != nullptr &&
         allowed.object->every && banned.object != nullptr &&
         Within(*banned.object, *allowed.object, words) &&
         Within(banned.subject, allowed.subject, words) &&
         RestWithin(ban, rule, words) && ban.phrases == rule.phrases;
}

// Whether whoever keeps `whole` keeps `part`.
bool Follows(const Act &part, const Act &whole, const WordList &words) {
  if (part.sentence.modal != whole.sentence.modal) return false;
  if (part.sentence.modal == RuleModal::kOnlyMay) {
    return Within(whole.subject, part.subject, words) &&
           ObjectWithin(part, whole, words) &&
           RestWithin(part.sentence, whole.sentence, words);
  }
  if (!Within(part.subject, whole.subject, words)) return false;
  // Who may not do a thing may not do a narrower one; who may do it may.
  if (Forbids(part.sentence.modal) || part.sentence.modal == RuleModal::kMay) {
    return ObjectWithin(part, whole, words) &&
           RestWithin(part.sentence, whole.sentence, words);
  }
  // Who does a narrower thing does the broader one, unless the duty is
  // towards each thing.
  bool every = part.object != nullptr && part.object->every;
  if (every && (whole.object == nullptr || !whole.object->every)) return false;
  bool object = every ? ObjectWithin(part, whole, words)
                      : ObjectWithin(whole, part, words);
  bool condition = whole.sentence.condition.empty() ||
                   whole.sentence.condition == part.sentence.condition;
  RuleSentence unconditional = part.sentence;
  unconditional.condition.clear();
  return object && condition &&
         RestWithin(whole.sentence, unconditional, words);
}

}  // namespace

absl::Status WordList::AddTerm(std::string_view term, std::string_view kinds) {
  std::vector<std::string> broader;
  for (std::string_view kind :
       absl::StrSplit(kinds, ',', absl::SkipWhitespace())) {
    broader.emplace_back(absl::StripAsciiWhitespace(kind));
  }
  if (!terms_.emplace(term, std::move(broader)).second) {
    return InvalidArgumentErrorBuilder() << "'" << term << "' is listed twice";
  }
  return absl::OkStatus();
}

absl::Status WordList::AddLine(std::string_view line) {
  std::pair<std::string_view, std::string_view> halves =
      absl::StrSplit(line, absl::MaxSplits(" : ", 1));
  std::vector<std::string> left =
      absl::StrSplit(halves.first, ' ', absl::SkipEmpty());
  absl::Span<const std::string> named = absl::MakeSpan(left).subspan(1);
  if (named.empty()) {
    return InvalidArgumentErrorBuilder() << "names no word";
  }
  for (const std::string &word : named) {
    if (IsReserved(word)) {
      return InvalidArgumentErrorBuilder()
             << "'" << word << "' belongs to the grammar";
    }
  }

  std::string word = absl::StrJoin(named, " ");
  bool added = false;
  if (left[0] == "term") return AddTerm(word, halves.second);
  if (left[0] == "verb" && named.size() == 2) {
    added = verbs_.insert(named[0]).second;
    verb_forms_.insert(named[1]);
  } else if (left[0] == "state" && named.size() == 1) {
    added = states_.insert(word).second;
  } else if (left[0] == "say" && !halves.second.empty()) {
    added = preferred_.emplace(halves.second, word).second;
  } else {
    return InvalidArgumentErrorBuilder()
           << "is none of 'term T : KINDS', 'verb BASE FORM', 'state S' and "
           << "'say WORD : INSTEAD OF'";
  }
  if (!added) {
    return InvalidArgumentErrorBuilder()
           << "'" << line << "' says again what an earlier line says";
  }
  return absl::OkStatus();
}

absl::Status WordList::CheckReferences() const {
  for (const auto &[term, kinds] : terms_) {
    for (const std::string &kind : kinds) {
      if (!terms_.contains(kind)) {
        return InvalidArgumentErrorBuilder()
               << "'" << kind << "', a kind of which is '" << term
               << "', is no term of the list";
      }
    }
  }
  for (const auto &[instead, word] : preferred_) {
    if (terms_.contains(instead) || verbs_.contains(instead) ||
        states_.contains(instead)) {
      return InvalidArgumentErrorBuilder()
             << "'" << instead << "' is both a word to use and one to replace";
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<WordList> WordList::Parse(std::string_view text) {
  WordList list;
  size_t number = 0;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    ++number;
    line = absl::StripAsciiWhitespace(line);
    if (line.empty() || line[0] == '#') continue;
    RETURN_IF_ERROR(list.AddLine(line)).SetPrepend()
        << "line " << number << ": ";
  }
  RETURN_IF_ERROR(list.CheckReferences());
  return list;
}

size_t WordList::TermLength(absl::Span<const std::string> tokens) const {
  size_t longest = 0;
  std::string term;
  for (size_t length = 1; length <= tokens.size(); ++length) {
    if (IsReserved(tokens[length - 1]) || tokens[length - 1] == ",") break;
    absl::StrAppend(&term, length == 1 ? "" : " ", tokens[length - 1]);
    if (terms_.contains(term)) longest = length;
  }
  return longest;
}

std::optional<std::string> WordList::Preferred(std::string_view word) const {
  auto preferred = preferred_.find(word);
  if (preferred == preferred_.end()) return std::nullopt;
  return preferred->second;
}

bool WordList::IsKindOf(std::string_view narrow, std::string_view broad) const {
  absl::btree_set<std::string> seen;
  std::vector<std::string> left = {std::string(narrow)};
  while (!left.empty()) {
    std::string term = std::move(left.back());
    left.pop_back();
    if (term == broad) return true;
    if (!seen.insert(term).second) continue;
    if (auto entry = terms_.find(term); entry != terms_.end()) {
      left.insert(left.end(), entry->second.begin(), entry->second.end());
    }
    // The term it ends with. A name in backticks may hold spaces, but no term
    // of the list holds a backtick.
    for (size_t space = term.find(' '); space != std::string::npos;
         space = term.find(' ', space + 1)) {
      std::string end = term.substr(space + 1);
      if (terms_.contains(end)) {
        left.push_back(std::move(end));
        break;
      }
    }
  }
  return false;
}

absl::StatusOr<RuleSentence> ParseRuleSentence(std::string_view text,
                                               const WordList &words) {
  std::string_view sentence = text;
  if (!absl::ConsumeSuffix(&sentence, ".")) {
    return InvalidArgumentErrorBuilder() << "does not end with a full stop";
  }
  ASSIGN_OR_RETURN(std::vector<std::string> tokens, Tokens(sentence));
  // The first word of a sentence has a capital, unless it is a name that has
  // none (dcfs), so a word of the grammar or of the list is found without it.
  if (!tokens.empty() && !IsCode(tokens[0]) &&
      words.TermLength(absl::MakeSpan(tokens)) == 0) {
    tokens[0][0] =
        absl::ascii_tolower(static_cast<unsigned char>(tokens[0][0]));
  }
  ASSIGN_OR_RETURN(RuleSentence parsed,
                   Parser(std::move(tokens), words).Sentence());
  parsed.text = std::string(text);
  return parsed;
}

RuleRelation CompareRules(const RuleSentence &first, const RuleSentence &second,
                          const WordList &words) {
  if (first.text == second.text) return RuleRelation::kRepeats;
  RuleRelation relation = RuleRelation::kNone;
  for (const Act &act : Acts(first)) {
    for (const Act &other : Acts(second)) {
      if (act.verb != other.verb) continue;
      if (Conflicts(act, other, words) || Conflicts(other, act, words)) {
        return RuleRelation::kConflict;
      }
      if (Follows(act, other, words)) relation = RuleRelation::kRepeats;
    }
  }
  return relation;
}

}  // namespace dcfs
