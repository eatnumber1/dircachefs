// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/rule_language.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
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

// The prepositions that a narrower noun does not make narrower: whoever does a
// thing without a large test may do it with another test.
constexpr std::array<std::string_view, 4> kExcluding = {"before", "outside",
                                                        "until", "without"};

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
  text = absl::StripLeadingAsciiWhitespace(text);
  while (!text.empty()) {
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
    text = absl::StripLeadingAsciiWhitespace(text.substr(length));
  }
  return tokens;
}

struct NounList {
  std::vector<RuleNoun> nouns;
  bool all = false;     // `and` joins them
  bool either = false;  // `or` does
  bool commas = false;  // a comma does, before the `and` or `or`
};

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
  absl::StatusOr<NounList> Nouns(bool commas);
  // Reads what joins a noun of `list` to the next: whether one follows.
  absl::StatusOr<bool> Joint(NounList &list, bool commas);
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

absl::StatusOr<bool> Parser::Joint(NounList &list, bool commas) {
  bool comma = commas && Consume(",");
  list.commas = list.commas || comma;
  if ((list.either && Peek() == "and") || (list.all && Peek() == "or")) {
    return Unexpected("a list with one of 'and' and 'or'");
  }
  if (Consume("and")) {
    list.all = true;
    return true;
  }
  if (Consume("or")) {
    list.either = true;
    return true;
  }
  if (!comma && list.commas && !list.all && !list.either) {
    return Unexpected("'and' or 'or'");
  }
  return comma;
}

absl::StatusOr<NounList> Parser::Nouns(bool commas) {
  NounList list;
  bool more = true;
  while (more) {
    // `must contain no timer` would be a second way to say `must not`.
    if (Peek() == "no") return Unexpected("a noun that is not denied");
    ASSIGN_OR_RETURN(RuleNoun noun, Noun());
    list.nouns.push_back(std::move(noun));
    ASSIGN_OR_RETURN(more, Joint(list, commas));
  }
  return list;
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
    ASSIGN_OR_RETURN(NounList list, Nouns(commas));
    phrase.nouns = std::move(list.nouns);
    phrase.all = list.all;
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
      ASSIGN_OR_RETURN(NounList list, Nouns(/*commas=*/true));
      sentence.objects = std::move(list.nouns);
      sentence.either_object = list.either;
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
  ASSIGN_OR_RETURN(NounList list, Nouns(/*commas=*/true));
  sentence.subjects = std::move(list.nouns);
  sentence.either_subject = list.either;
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

bool Forbids(RuleModal modal) {
  return modal == RuleModal::kMustNot || modal == RuleModal::kShouldNot;
}

bool IsDuty(RuleModal modal) {
  return modal == RuleModal::kMust || modal == RuleModal::kShould;
}

// What tells the acts of a sentence apart that are ruled on by themselves, for
// one of its subjects, verbs and objects.
std::tuple<size_t, size_t, size_t> GroupOf(const RuleSentence &sentence,
                                           size_t subject, size_t verb,
                                           size_t object) {
  if (!IsDuty(sentence.modal)) return {subject, verb, object};
  return {sentence.either_subject ? 0 : subject, 0,
          sentence.either_object ? 0 : object};
}

// What a sentence rules on. A duty is kept by one act of each group; any other
// sentence has each act in a group by itself.
std::vector<std::vector<Act>> Acts(const RuleSentence &sentence) {
  std::vector<const RuleNoun *absl_nullable> objects;
  objects.reserve(sentence.objects.size() + 1);
  for (const RuleNoun &object : sentence.objects) objects.push_back(&object);
  if (objects.empty()) objects.push_back(nullptr);

  absl::btree_map<std::tuple<size_t, size_t, size_t>, std::vector<Act>> groups;
  for (size_t s = 0; s < sentence.subjects.size(); ++s) {
    for (size_t v = 0; v < sentence.verbs.size(); ++v) {
      for (size_t o = 0; o < objects.size(); ++o) {
        groups[GroupOf(sentence, s, v, o)].push_back(
            {.sentence = sentence,
             .subject = sentence.subjects[s],
             .verb = sentence.verbs[v],
             .object = objects[o]});
      }
    }
  }
  std::vector<std::vector<Act>> acts;
  acts.reserve(groups.size());
  for (auto &[key, group] : groups) acts.push_back(std::move(group));
  return acts;
}

bool Within(const RuleNoun &narrow, const RuleNoun &broad,
            const WordList &words) {
  return words.IsKindOf(narrow.term, broad.term) &&
         (broad.qualifier.empty() || broad.qualifier == narrow.qualifier);
}

// Whether each noun of `narrow` is within one of `broad`.
bool EachWithin(absl::Span<const RuleNoun> narrow,
                absl::Span<const RuleNoun> broad, const WordList &words) {
  return absl::c_all_of(narrow, [&](const RuleNoun &noun) {
    return absl::c_any_of(broad, [&](const RuleNoun &other) {
      return Within(noun, other, words);
    });
  });
}

bool ObjectWithin(const Act &narrow, const Act &broad, const WordList &words) {
  if (broad.object == nullptr) return true;
  return narrow.object != nullptr &&
         Within(*narrow.object, *broad.object, words);
}

bool IsOnly(const RulePhrase &phrase) {
  return absl::StartsWith(phrase.preposition, "only ");
}

bool PhraseWithin(const RulePhrase &narrow, const RulePhrase &broad,
                  const WordList &words) {
  if (narrow.text == broad.text) return true;
  if (narrow.preposition != broad.preposition || narrow.nouns.empty() ||
      narrow.all || broad.all || IsOnly(narrow) ||
      Contains(kExcluding, narrow.preposition)) {
    return false;
  }
  return EachWithin(narrow.nouns, broad.nouns, words);
}

// Whether the phrases and states that narrow `broad` narrow `narrow` too.
bool MannerWithin(const RuleSentence &narrow, const RuleSentence &broad,
                  const WordList &words) {
  if (!broad.states.empty() && broad.states != narrow.states) return false;
  return absl::c_all_of(broad.phrases, [&](const RulePhrase &phrase) {
    return absl::c_any_of(narrow.phrases, [&](const RulePhrase &other) {
      return PhraseWithin(other, phrase, words);
    });
  });
}

bool ConditionWithin(const RuleSentence &narrow, const RuleSentence &broad) {
  return broad.condition.empty() || broad.condition == narrow.condition;
}

// Whether no one can do `duty` and keep `ban`, in some case that both speak
// of.
bool DutyConflicts(const Act &duty, const Act &ban, const WordList &words) {
  // A duty towards each thing of a kind meets a ban on some of them.
  bool some_banned = duty.object != nullptr && duty.object->every &&
                     ban.object != nullptr &&
                     Within(*ban.object, *duty.object, words);
  if (!some_banned && !ObjectWithin(duty, ban, words)) return false;
  if (!MannerWithin(duty.sentence, ban.sentence, words)) return false;
  if (!ConditionWithin(duty.sentence, ban.sentence) &&
      !ConditionWithin(ban.sentence, duty.sentence)) {
    return false;
  }
  if (ban.sentence.modal == RuleModal::kOnlyMay) {
    return !EachWithin({duty.subject}, ban.sentence.subjects, words);
  }
  return Within(duty.subject, ban.subject, words) ||
         Within(ban.subject, duty.subject, words);
}

// Whether `allowed` is, or includes, what `ban` forbids.
bool Conflicts(const Act &allowed, const Act &ban, const WordList &words) {
  RuleModal modal = allowed.sentence.modal;
  bool only = ban.sentence.modal == RuleModal::kOnlyMay;
  if (allowed.verb != ban.verb || Forbids(modal) ||
      (!only && !Forbids(ban.sentence.modal))) {
    return false;
  }
  if (IsDuty(modal)) return DutyConflicts(allowed, ban, words);

  if (!ObjectWithin(allowed, ban, words) ||
      !MannerWithin(allowed.sentence, ban.sentence, words) ||
      !ConditionWithin(allowed.sentence, ban.sentence)) {
    return false;
  }
  if (!only) return Within(allowed.subject, ban.subject, words);
  // Two rules may leave an act to a group and to a member of it.
  bool member =
      modal == RuleModal::kOnlyMay &&
      EachWithin(ban.sentence.subjects, allowed.sentence.subjects, words);
  return !member &&
         !EachWithin({allowed.subject}, ban.sentence.subjects, words);
}

// Whether whoever keeps `whole` keeps `part`.
bool Follows(const Act &part, const Act &whole, const WordList &words) {
  if (part.verb != whole.verb || part.sentence.modal != whole.sentence.modal ||
      !ConditionWithin(part.sentence, whole.sentence)) {
    return false;
  }
  if (IsDuty(part.sentence.modal)) {
    // Who does a narrower thing does the broader one, unless the duty is
    // towards each thing.
    bool every = part.object != nullptr && part.object->every;
    if (every && (whole.object == nullptr || !whole.object->every)) {
      return false;
    }
    return Within(part.subject, whole.subject, words) &&
           (every ? ObjectWithin(part, whole, words)
                  : ObjectWithin(whole, part, words)) &&
           MannerWithin(whole.sentence, part.sentence, words);
  }
  // Who may not do a thing may not do a narrower one; who may do it may. But
  // `only in a test` says more than the rule without it.
  bool subject =
      part.sentence.modal == RuleModal::kOnlyMay
          ? EachWithin(whole.sentence.subjects, part.sentence.subjects, words)
          : Within(part.subject, whole.subject, words);
  bool limits =
      absl::c_any_of(part.sentence.phrases, [&](const RulePhrase &phrase) {
        return IsOnly(phrase) &&
               absl::c_none_of(whole.sentence.phrases,
                               [&](const RulePhrase &other) {
                                 return other.text == phrase.text;
                               });
      });
  return subject && !limits && ObjectWithin(part, whole, words) &&
         MannerWithin(part.sentence, whole.sentence, words);
}

// Whether `ban` bans each way to keep some duty, or to use some permission,
// of `rule`.
bool SentenceConflicts(const RuleSentence &rule, const RuleSentence &ban,
                       const WordList &words) {
  std::vector<std::vector<Act>> bans = Acts(ban);
  return absl::c_any_of(Acts(rule), [&](const std::vector<Act> &group) {
    return absl::c_all_of(group, [&](const Act &act) {
      return absl::c_any_of(bans, [&](const std::vector<Act> &banned) {
        return absl::c_any_of(banned, [&](const Act &other) {
          return Conflicts(act, other, words);
        });
      });
    });
  });
}

// Whether each way to keep some group of `whole` keeps one group of `part`.
bool SentenceFollows(const RuleSentence &part, const RuleSentence &whole,
                     const WordList &words) {
  std::vector<std::vector<Act>> parts = Acts(part);
  return absl::c_any_of(Acts(whole), [&](const std::vector<Act> &ways) {
    return absl::c_any_of(parts, [&](const std::vector<Act> &group) {
      return absl::c_all_of(ways, [&](const Act &way) {
        return absl::c_any_of(
            group, [&](const Act &act) { return Follows(act, way, words); });
      });
    });
  });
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
  if (SentenceConflicts(first, second, words) ||
      SentenceConflicts(second, first, words)) {
    return RuleRelation::kConflict;
  }
  return SentenceFollows(first, second, words) ? RuleRelation::kRepeats
                                               : RuleRelation::kNone;
}

}  // namespace dcfs
