// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/weakens_rosters.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/types/span.h"
#include "tools/weakens.h"
#include "tools/weakens_text.h"

namespace dcfs {
namespace {

// A token of a Starlark file: a string, a name, a number or one character.
// Comments and whitespace are none.
struct Token {
  std::string_view text;
  int line = 0;
  size_t column = 0;   // from the left margin, 0
  size_t partner = 0;  // for an opening bracket: its closer's index
};

bool IsString(const Token &token) {
  return token.text.front() == '"' || token.text.front() == '\'';
}

bool IsName(const Token &token) {
  return absl::ascii_isalpha(static_cast<unsigned char>(token.text.front())) ||
         token.text.front() == '_';
}

bool Opens(const Token &token) {
  return token.text == "(" || token.text == "[" || token.text == "{";
}

bool Closes(const Token &token) {
  return token.text == ")" || token.text == "]" || token.text == "}";
}

// The words of the string `token`, without its quotes.
std::string_view WordsOf(const Token &token) {
  std::string_view text = token.text;
  constexpr std::string_view kLongQuote = R"(""")";
  size_t quote = LongLiteralAt(text, 0).has_value() ? kLongQuote.size() : 1;
  size_t quotes = 2 * quote;
  if (text.size() < quotes) return {};
  return text.substr(quote, text.size() - quotes);
}

size_t TokenLength(std::string_view text, size_t at) {
  char c = text[at];
  if (c == '"' || c == '\'') return LiteralEnd(text, at) - at;
  if (absl::ascii_isalpha(static_cast<unsigned char>(c)) || c == '_') {
    return NameEnd(text, at) - at;
  }
  if (absl::ascii_isdigit(static_cast<unsigned char>(c))) {
    return NumberEnd(text, at) - at;
  }
  return 1;
}

std::vector<Token> TokensOf(std::string_view text) {
  std::vector<Token> tokens;
  std::vector<size_t> open;
  int line = 1;
  size_t line_start = 0;
  for (size_t at = 0; at < text.size();) {
    if (text[at] == '#') {
      at = std::min(text.find('\n', at), text.size());
      continue;
    }
    if (absl::ascii_isspace(static_cast<unsigned char>(text[at]))) {
      if (text[at] == '\n') {
        ++line;
        line_start = at + 1;
      }
      ++at;
      continue;
    }
    Token token = {.text = text.substr(at, TokenLength(text, at)),
                   .line = line,
                   .column = at - line_start};
    line += static_cast<int>(absl::c_count(token.text, '\n'));
    at += token.text.size();
    if (Closes(token) && !open.empty()) {
      tokens[open.back()].partner = tokens.size();
      open.pop_back();
    }
    if (Opens(token)) open.push_back(tokens.size());
    tokens.push_back(token);
  }
  // A bracket that is never closed runs to the end.
  for (size_t opener : open) tokens[opener].partner = tokens.size();
  return tokens;
}

// The tokens from `begin` up to `end`.
struct Range {
  size_t begin = 0;
  size_t end = 0;
};

class Reader {
 public:
  Reader(std::string_view text, const RosterRules &rules)
      : tokens_(TokensOf(text)), rules_(rules) {}

  Rosters Read() {
    std::vector<Range> statements = Statements();
    for (const Range &statement : statements) ReadNames(statement);
    for (const Range &statement : statements) ReadStatement(statement);
    for (const std::string &name : rules_.constants) Refer(name);
    return std::move(rosters_);
  }

 private:
  bool Is(size_t at, std::string_view text) const {
    return at < tokens_.size() && tokens_[at].text == text;
  }

  // Past the token at `at`, or past the bracket that it opens.
  size_t After(size_t at) const {
    return Opens(tokens_[at]) ? tokens_[at].partner + 1 : at + 1;
  }

  // The statements at the left margin, a `def` with its body.
  std::vector<Range> Statements() const {
    std::vector<Range> statements;
    for (size_t at = 0; at < tokens_.size(); at = After(at)) {
      if (tokens_[at].column != 0) continue;
      if (!statements.empty()) statements.back().end = at;
      statements.push_back({.begin = at, .end = tokens_.size()});
    }
    return statements;
  }

  // Reads what `statement` gives a name: a constant, or a `load`.
  void ReadNames(const Range &statement) {
    size_t at = statement.begin;
    if (IsName(tokens_[at]) && Is(at + 1, "=")) {
      constants_[tokens_[at].text] = {.begin = at + 2, .end = statement.end};
      rosters_.constants.emplace(tokens_[at].text);
    }
    if (!Is(at, "load") || !Is(at + 1, "(")) return;
    for (size_t i = at + 2; i < tokens_[at + 1].partner; ++i) {
      if (!IsString(tokens_[i])) continue;
      std::string_view original = WordsOf(tokens_[i]);
      loads_[Is(i - 1, "=") ? tokens_[i - 2].text : original] = original;
    }
  }

  // Whether a call of a test rule starts at `at`.
  bool IsTestCall(size_t at) const {
    return IsName(tokens_[at]) && Is(at + 1, "(") &&
           (tokens_[at].text.ends_with("_test") ||
            rules_.macros.contains(tokens_[at].text));
  }

  // Brings `makes` (ReadStatement) past the token at `at`.
  void Track(size_t at, std::vector<bool> &makes) const {
    if (IsTestCall(at)) makes.assign(makes.size(), true);
    if (Opens(tokens_[at])) makes.push_back(false);
    if (Closes(tokens_[at]) && makes.size() > 1) makes.pop_back();
  }

  // Reads the calls and the loops of `statement`.
  void ReadStatement(const Range &statement) {
    macro_ = {};
    size_t begin = statement.begin;
    if (Is(begin, "def") && Is(begin + 2, "(")) {
      macro_ = tokens_[begin + 1].text;
      ReadAttributes(begin + 1);  // the defaults of its parameters
      begin = After(begin + 2);
    }
    // Whether each open bracket, or the body of the `def`, has a test's call
    // so far. A loop of a `def` comes before its calls.
    std::vector<bool> makes = {
        !macro_.empty() && HasTestCall({.begin = begin, .end = statement.end})};
    for (size_t at = begin; at < statement.end; ++at) {
      if (IsName(tokens_[at]) && Is(at + 1, "(")) ReadAttributes(at);
      Track(at, makes);
      if (Is(at, "for") && makes.back() && !OnlyRefuses(at, statement.end)) {
        Collect(Iterated(at, statement.end), true);
      }
    }
  }

  // Whether the `for` at `at` starts a loop that calls `fail` and no test rule:
  // it checks its list, and makes no test from it.
  bool OnlyRefuses(size_t at, size_t end) const {
    // A comprehension's bracket closes first.
    Range body = {.begin = at, .end = at};
    bool fails = false;
    while (body.end < end && !Closes(tokens_[body.end]) &&
           (tokens_[body.end].line == tokens_[at].line ||
            tokens_[body.end].column > tokens_[at].column)) {
      fails = fails || Is(body.end, "fail");
      body.end = After(body.end);
    }
    return fails && !HasTestCall(body);
  }

  bool HasTestCall(const Range &range) const {
    for (size_t at = range.begin; at < range.end; ++at) {
      if (IsTestCall(at)) return true;
    }
    return false;
  }

  // What the `for` at `at` goes over: from its `in` to the next clause, the
  // `:` of a loop or the end of the bracket.
  Range Iterated(size_t at, size_t end) const {
    while (at < end && !Is(at, "in")) at = After(at);
    Range range = {.begin = std::min(at + 1, end), .end = end};
    for (size_t i = range.begin; i < end; i = After(i)) {
      if (Closes(tokens_[i]) || Is(i, "for") || Is(i, "if") || Is(i, ":")) {
        range.end = i;
        break;
      }
    }
    return range;
  }

  // Reads the attributes of the call at `call` that tests are made from.
  void ReadAttributes(size_t call) {
    std::string_view macro = tokens_[call].text;
    bool is_test = IsTestCall(call);
    size_t end = tokens_[call + 1].partner;
    for (size_t at = call + 2; at < end;) {
      size_t next = at;
      while (next < end && !Is(next, ",")) next = After(next);
      if (IsName(tokens_[at]) && Is(at + 1, "=")) {
        std::string_view name = tokens_[at].text;
        Range value = {.begin = at + 2, .end = std::min(next, end)};
        if (rules_.parameters.contains(absl::StrCat(macro, ".", name))) {
          Collect(value, true);
        } else if ((is_test && (name == "srcs" || name == "data")) ||
                   (macro == "test_suite" && name == "tests")) {
          // The strings written here are judged by their lines.
          Collect(value, false);
        }
      }
      at = next + 1;
    }
  }

  // Whether `range` has `text` outside every bracket in it.
  std::optional<size_t> Find(const Range &range, std::string_view text) const {
    for (size_t at = range.begin; at < range.end; at = After(at)) {
      if (Is(at, text)) return at;
    }
    return std::nullopt;
  }

  // Takes the entries of the expression `range`; those written in it only with
  // `inline_too`, those of the constants that it names always.
  // NOLINTBEGIN(misc-no-recursion): as deep as the expression, and a constant
  // is read once.
  void Collect(const Range &range, bool inline_too) {
    for (size_t at = range.begin; at < range.end; at = After(at)) {
      const Token &token = tokens_[at];
      bool after_value = at > range.begin &&
                         (IsName(tokens_[at - 1]) || Closes(tokens_[at - 1]));
      if (IsName(token) && !Is(at - 1, ".")) {
        // `f(` is a function, and `x = ` in its arguments no value.
        if (!Is(at + 1, "(") && !Is(at + 1, "=")) Refer(token.text);
      } else if (Opens(token)) {
        CollectBracket(at, after_value, inline_too);
      }
    }
  }

  // The same for the bracket that opens at `at`; `after_value` when it is a
  // call's, or an index.
  void CollectBracket(size_t at, bool after_value, bool inline_too) {
    Range inner = {.begin = at + 1, .end = tokens_[at].partner};
    bool is_paren = Is(at, "(");
    if (is_paren && (after_value || !Find(inner, ","))) {
      Collect(inner, inline_too);
    } else if (std::optional<size_t> loop = Find(inner, "for")) {
      Collect(Iterated(*loop, inner.end), inline_too);
    } else if (!after_value && inline_too) {
      TakeEntries(inner);
    }
  }

  // Reads the entries of the constant `name`, once.
  void Refer(std::string_view name) {
    if (auto constant = constants_.find(name); constant != constants_.end()) {
      if (referred_.emplace(name).second) Collect(constant->second, true);
    } else if (auto load = loads_.find(name); load != loads_.end()) {
      rosters_.loaded.emplace(load->second);
    } else if (!macro_.empty()) {
      rosters_.parameters.insert(absl::StrCat(macro_, ".", name));
    }
  }
  // NOLINTEND(misc-no-recursion)

  // Takes the elements of the list, tuple or dict whose inside is `range`.
  void TakeEntries(const Range &range) {
    for (size_t at = range.begin; at < range.end;) {
      size_t next = at;
      while (next < range.end && !Is(next, ",")) next = After(next);
      TakeEntry({.begin = at, .end = std::min(next, range.end)});
      at = next + 1;
    }
  }

  void TakeEntry(const Range &range) {
    RosterEntry entry;
    entry.line = tokens_[range.begin].line;
    bool named = false;
    for (size_t at = range.begin; at < range.end; ++at) {
      if (!named && IsString(tokens_[at])) {
        named = true;
        entry.name = std::string(WordsOf(tokens_[at]));
        entry.line = tokens_[at].line;
      } else {
        absl::StrAppend(&entry.rest, entry.rest.empty() ? "" : " ",
                        tokens_[at].text);
      }
    }
    if (!named) entry.name = std::exchange(entry.rest, "");
    rosters_.entries.push_back(std::move(entry));
  }

  std::vector<Token> tokens_;
  const RosterRules &rules_;
  absl::flat_hash_map<std::string_view, Range> constants_;
  absl::flat_hash_map<std::string_view, std::string_view> loads_;
  absl::flat_hash_set<std::string> referred_;
  std::string_view macro_;  // the `def` that is read, or none
  Rosters rosters_;
};

// The entries of `from` that `to` has not, one of `to` for one of `from`.
std::vector<RosterEntry> Without(const std::vector<RosterEntry> &from,
                                 const std::vector<RosterEntry> &to) {
  absl::flat_hash_map<std::string, int> left;
  for (const RosterEntry &entry : to) ++left[entry.name];
  std::vector<RosterEntry> without;
  for (const RosterEntry &entry : from) {
    if (--left[entry.name] < 0) without.push_back(entry);
  }
  return without;
}

// Whether the words of an entry besides its name can tell it from another: a
// string or a name is in them.
bool SaysMuch(std::string_view rest) {
  return absl::c_any_of(absl::StrSplit(rest, ' '), [](std::string_view word) {
    return word != "True" && word != "False" && word != "None" &&
           absl::c_any_of(word, [](char c) {
             return absl::ascii_isalpha(static_cast<unsigned char>(c));
           });
  });
}

// Whether one entry of `rosters` and no other has the words `rest`.
bool IsOnlyOne(const Rosters &rosters, std::string_view rest) {
  return absl::c_count_if(rosters.entries, [rest](const RosterEntry &entry) {
           return entry.rest == rest;
         }) == 1;
}

// Whether `lost`, gone in `change`, only got the name of `gained`: the other
// words of both are the same, and no third entry has them.
bool IsNewNameOf(const RosterEntry &gained, const RosterEntry &lost,
                 const RosterChange &change) {
  return gained.rest == lost.rest && SaysMuch(lost.rest) &&
         IsOnlyOne(change.before, lost.rest) &&
         IsOnlyOne(change.after, lost.rest);
}

// Takes from `lost` each entry that `excuses` with one of `gained`, which
// excuses no other.
void Excuse(
    std::vector<RosterEntry> &lost, std::vector<RosterEntry> &gained,
    absl::FunctionRef<bool(const RosterEntry &, const RosterEntry &)> excuses) {
  std::erase_if(lost, [&](const RosterEntry &entry) {
    auto by = absl::c_find_if(gained, [&](const RosterEntry &other) {
      return excuses(other, entry);
    });
    if (by == gained.end()) return false;
    gained.erase(by);
    return true;
  });
}

// Whether the roster entry `name` of the BUILD file `build` names one of the
// files `deleted`.
bool NamesDeleted(std::string_view name, std::string_view build,
                  const absl::flat_hash_set<std::string> &deleted) {
  std::string_view package = build.substr(0, build.rfind('/') + 1);
  return deleted.contains(absl::StrCat(package, name));
}

}  // namespace

Rosters RostersOf(std::string_view text, const RosterRules &rules) {
  return Reader(text, rules).Read();
}

std::vector<WeakensFinding> LostEntries(
    absl::Span<const RosterChange> changes,
    const absl::flat_hash_set<std::string> &deleted) {
  // The entries that each change loses and gains.
  std::vector<std::vector<RosterEntry>> lost;
  std::vector<std::vector<RosterEntry>> gained;
  for (const RosterChange &change : changes) {
    lost.push_back(Without(change.before.entries, change.after.entries));
    gained.push_back(Without(change.after.entries, change.before.entries));
  }
  for (std::vector<RosterEntry> &from : lost) {
    for (std::vector<RosterEntry> &to : gained) {
      Excuse(from, to, [](const RosterEntry &other, const RosterEntry &entry) {
        return other.name == entry.name;
      });
    }
  }
  std::vector<WeakensFinding> findings;
  for (size_t at = 0; at < changes.size(); ++at) {
    const RosterChange &change = changes[at];
    Excuse(lost[at], gained[at],
           [&](const RosterEntry &other, const RosterEntry &entry) {
             return IsNewNameOf(other, entry, change);
           });
    for (const RosterEntry &entry : lost[at]) {
      if (NamesDeleted(entry.name, change.path, deleted)) continue;
      findings.push_back({.kind = WeakensFindingKind::kDeletedTest,
                          .name = entry.name,
                          .file = change.path,
                          .line = entry.line,
                          .old_text = absl::StrCat("\"", entry.name, "\""),
                          .from_roster = true});
    }
  }
  return findings;
}

}  // namespace dcfs
