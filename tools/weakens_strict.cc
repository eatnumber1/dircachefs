// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/weakens_strict.h"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/functional/function_ref.h"
#include "absl/strings/ascii.h"
#include "absl/strings/escaping.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "absl/types/optional_ref.h"
#include "tools/weakens_text.h"

namespace dcfs {
namespace {

bool IsOneOf(std::string_view name, std::span<const std::string_view> names) {
  return absl::c_linear_search(names, name);
}

// Where the walk over a text is: past a literal in one step, and how many
// brackets are open.
struct Cursor {
  size_t at = 0;
  int depth = 0;

  void Step(std::string_view text) {
    char c = text[at];
    if (c == '"' || c == '\'') {
      at = LiteralEnd(text, at);
      return;
    }
    if (c == '(' || c == '[' || c == '{') ++depth;
    if (c == ')' || c == ']' || c == '}') --depth;
    ++at;
  }
};

// The top-level parts of `text` between the `separator`s that are in no
// bracket and no literal; the empty one after a trailing comma is left out.
std::vector<std::string_view> SplitAt(std::string_view text, char separator) {
  std::vector<std::string_view> parts;
  size_t begin = 0;
  Cursor cursor;
  while (cursor.at < text.size()) {
    if (text[cursor.at] == separator && cursor.depth == 0) {
      parts.push_back(
          absl::StripAsciiWhitespace(text.substr(begin, cursor.at - begin)));
      begin = cursor.at + 1;
    }
    cursor.Step(text);
  }
  std::string_view last = absl::StripAsciiWhitespace(text.substr(begin));
  if (!last.empty()) parts.push_back(last);
  return parts;
}

// `head(a, b)`, `head{a, b}` or `[a, b]`, all of a text.
struct Bracketed {
  std::string_view head;  // empty for a bare bracket
  char open = 0;
  std::vector<std::string_view> elements;
};

std::optional<Bracketed> ParseBracketed(std::string_view text) {
  size_t open = text.find_first_of("([{\"'");
  if (open == std::string_view::npos || text[open] == '"' ||
      text[open] == '\'') {
    return std::nullopt;
  }
  Cursor cursor{.at = open};
  do {
    cursor.Step(text);
  } while (cursor.depth > 0 && cursor.at < text.size());
  if (cursor.depth > 0 || cursor.at != text.size()) return std::nullopt;
  return Bracketed{
      .head = text.substr(0, open),
      .open = text[open],
      .elements = SplitAt(text.substr(open + 1, text.size() - open - 2), ',')};
}

// The value of a text that is only string literals, adjacent ones joined, or
// none: an encoding prefix or an escape that Abseil does not read.
std::optional<std::string> StringValue(std::string_view text) {
  if (!IsLiteralArg(text)) return std::nullopt;
  std::string value;
  while (!text.empty()) {
    size_t quote = text.find_first_of("\"'");
    if (quote == std::string_view::npos) return std::nullopt;  // a number
    std::string_view prefix = text.substr(0, quote);
    bool raw = prefix == "R" || prefix == "r";
    if (!prefix.empty() && !raw) return std::nullopt;
    size_t end = LiteralEnd(text, quote);
    std::string_view body = text.substr(quote + 1, end - quote - 2);
    if (std::optional<LongLiteral> literal = LongLiteralAt(text, quote)) {
      body = text.substr(literal->body,
                         end - literal->closer.size() - literal->body);
    }
    std::string piece(body);
    if (!raw && !absl::CUnescape(body, &piece)) return std::nullopt;
    value += piece;
    text = absl::StripLeadingAsciiWhitespace(text.substr(end));
  }
  return value;
}

// Whether `text` is a value that no code under test can define: literals, a
// constant of the language, or an errno, a minus sign allowed.
bool IsPinned(std::string_view text) {
  constexpr std::string_view kOwn[] = {"true",    "false",       "nullptr",
                                       "True",    "False",       "None",
                                       "nullopt", "std::nullopt"};
  if (IsLiteralArg(text) || IsOneOf(text, kOwn)) return true;
  absl::ConsumePrefix(&text, "-");
  return text.size() > 1 && text[0] == 'E' && absl::c_all_of(text, [](char c) {
           return absl::ascii_isupper(static_cast<unsigned char>(c)) ||
                  absl::ascii_isdigit(static_cast<unsigned char>(c));
         });
}

// Whether `text` is the name of a constant: kName or NAME, with its scopes, a
// minus sign allowed. Python's mock.ANY is none: it equals every value.
bool IsConstantName(std::string_view text) {
  absl::ConsumePrefix(&text, "-");
  if (size_t scope = text.rfind("::"); scope != std::string_view::npos) {
    std::string_view scopes = text.substr(0, scope);
    if (!absl::c_all_of(scopes, [](char c) {
          return absl::ascii_isalnum(static_cast<unsigned char>(c)) ||
                 c == '_' || c == ':';
        })) {
      return false;
    }
    text.remove_prefix(scope + 2);
  }
  if (text.empty() || NameEnd(text, 0) != text.size()) return false;
  if (text == "ANY") return false;
  if (text.size() > 1 && text[0] == 'k' &&
      absl::ascii_isupper(static_cast<unsigned char>(text[1]))) {
    return true;
  }
  return text.size() > 1 &&
         absl::ascii_isupper(static_cast<unsigned char>(text[0])) &&
         absl::c_none_of(text, [](char c) {
           return absl::ascii_islower(static_cast<unsigned char>(c));
         });
}

// Whether `text` is one fixed value: a pinned one or the name of a constant.
bool IsFixed(std::string_view text) {
  return IsPinned(text) || IsConstantName(text);
}

// Whether both are fixed values and `to` pins as much: a pinned value stays
// pinned, since a constant may be the product's own, which then would be
// compared with itself.
bool IsAnotherFixed(std::string_view from, std::string_view to) {
  return IsFixed(from) && IsFixed(to) && (IsPinned(to) || !IsPinned(from));
}

bool IsStrCat(std::string_view head) {
  return head == "absl::StrCat" || head == "StrCat";
}

// Whether `value` builds one value from its elements: a list, tuple, dict or
// set display, a braced initializer of a type, or a call that does no more.
bool IsBuilt(const Bracketed &value) {
  constexpr std::string_view kBuilders[] = {
      "",     "std::string", "std::string_view", "frozenset", "set", "dict",
      "list", "tuple"};
  if (value.open == '[') return value.head.empty();
  if (value.open == '(') {
    return IsOneOf(value.head, kBuilders) || IsStrCat(value.head);
  }
  return value.head.find_first_of("[]().+-") == std::string_view::npos;
}

// NOLINTBEGIN(misc-no-recursion): each level takes a bracket off the text.
bool IsSameShape(std::string_view from, std::string_view to);

// Whether the element `to` of a built value is `from` with other fixed
// values: `key: value` and `.name = value` by their two parts.
bool IsSameElement(std::string_view from, std::string_view to) {
  if (IsSameShape(from, to)) return true;
  for (char separator : {':', '='}) {
    std::vector<std::string_view> a = SplitAt(from, separator);
    std::vector<std::string_view> b = SplitAt(to, separator);
    if (a.size() == 2 && b.size() == 2 && IsSameShape(a[0], b[0]) &&
        IsSameShape(a[1], b[1])) {
      return true;
    }
  }
  return false;
}

// Whether each element of `from` has, in order, one of its own in `to` that
// `matches`, and every other element of `to` `may_be_new`: a list that loses
// none.
bool KeepsEach(
    std::span<const std::string_view> from,
    std::span<const std::string_view> to,
    absl::FunctionRef<bool(std::string_view, std::string_view)> matches,
    absl::FunctionRef<bool(std::string_view)> may_be_new) {
  size_t next = 0;
  for (std::string_view element : to) {
    if (next < from.size() && matches(from[next], element)) {
      ++next;
    } else if (!may_be_new(element)) {
      return false;
    }
  }
  return next == from.size();
}

// Whether the value `to` is `from` with other fixed values in the same
// places, none of its elements gone: one exact value for another.
bool IsSameShape(std::string_view from, std::string_view to) {
  if (from == to || IsAnotherFixed(from, to)) return true;
  std::optional<Bracketed> a = ParseBracketed(from);
  std::optional<Bracketed> b = ParseBracketed(to);
  if (!a || !b || a->head != b->head || a->open != b->open || !IsBuilt(*a)) {
    return false;
  }
  if (IsStrCat(a->head)) {
    // Text joined from the same parts: only the pinned ones may differ.
    std::erase_if(a->elements, IsPinned);
    std::erase_if(b->elements, IsPinned);
    return a->elements == b->elements;
  }
  return KeepsEach(a->elements, b->elements, IsSameElement,
                   [](std::string_view) { return true; });
}
// NOLINTEND(misc-no-recursion)

// A matcher: its name with no scope, and its arguments. A bare value is Eq.
struct Matcher {
  std::string_view name;
  std::vector<std::string_view> args;
};

std::optional<Matcher> ParseMatcher(std::string_view text) {
  if (IsFixed(text)) return Matcher{.name = "Eq", .args = {text}};
  std::optional<Bracketed> call = ParseBracketed(text);
  if (!call) return std::nullopt;
  if (IsStrCat(call->head) || call->open == '{') {
    if (!IsBuilt(*call)) return std::nullopt;
    return Matcher{.name = "Eq", .args = {text}};
  }
  if (call->open != '(' || call->head.empty()) return std::nullopt;
  absl::ConsumePrefix(&call->head, "::");
  if (!absl::ConsumePrefix(&call->head, "testing::")) {
    absl::ConsumePrefix(&call->head, "absl_testing::");
  }
  if (call->head == "StrEq") call->head = "Eq";
  if (call->head == "IsEmpty") call->head = "ElementsAre";
  return Matcher{.name = call->head, .args = std::move(call->elements)};
}

// Whether a string that `to` accepts always has what the substring matcher
// `from` (HasSubstr, StartsWith, EndsWith) asks for.
bool HasItsText(const Matcher &from, const Matcher &to) {
  if (from.args.size() != 1 || to.args.size() != 1) return false;
  std::optional<std::string> part = StringValue(from.args[0]);
  std::optional<std::string> whole = StringValue(to.args[0]);
  if (!part || !whole) return false;
  bool exact = to.name == "Eq" || to.name == from.name;
  if (from.name == "HasSubstr") {
    return (exact || to.name == "StartsWith" || to.name == "EndsWith") &&
           absl::StrContains(*whole, *part);
  }
  if (from.name == "StartsWith") {
    return exact && absl::StartsWith(*whole, *part);
  }
  return from.name == "EndsWith" && exact && absl::EndsWith(*whole, *part);
}

// Whether `from` and `to` are literals of two values: a value equal to `to`
// is not equal to `from`.
bool AreOtherStrings(std::string_view from, std::string_view to) {
  std::optional<std::string> a = StringValue(from);
  std::optional<std::string> b = StringValue(to);
  return a && b && *a != *b;
}

// Whether `from` and `to` are plain decimal integers of two values.
bool AreOtherIntegers(std::string_view from, std::string_view to) {
  auto plain = [](std::string_view text) {
    return (text == "0" || !absl::StartsWith(text, "0")) &&
           absl::c_all_of(text, [](char c) {
             return absl::ascii_isdigit(static_cast<unsigned char>(c));
           });
  };
  return plain(from) && plain(to) && from != to;
}

// NOLINTBEGIN(misc-no-recursion): each level takes a matcher's brackets off.
bool Implies(std::string_view to_text, std::string_view from_text);

// Whether each argument of `to` implies the one of `from` in its place.
bool EachImplies(const Matcher &to, const Matcher &from) {
  if (to.args.size() != from.args.size()) return false;
  for (size_t k = 0; k < to.args.size(); ++k) {
    if (!Implies(to.args[k], from.args[k])) return false;
  }
  return true;
}

// Whether StatusIs `to` implies StatusIs `from`: another code is another exact
// value, and a message asked for stays asked for.
bool StatusImplies(const Matcher &to, const Matcher &from) {
  if (from.args.empty() || to.args.size() < from.args.size()) return false;
  if (!Implies(to.args[0], from.args[0])) return false;
  return from.args.size() < 2 || Implies(to.args[1], from.args[1]);
}

// Whether Eq `to` implies `from`, "not" another Eq: they name two literals of
// different values.
bool IsAnotherValue(const Matcher &to, const Matcher &from) {
  if (from.args.size() != 1 || to.args.size() != 1) return false;
  std::optional<Matcher> inner = ParseMatcher(from.args[0]);
  return inner && inner->name == "Eq" && inner->args.size() == 1 &&
         (AreOtherStrings(inner->args[0], to.args[0]) ||
          AreOtherIntegers(inner->args[0], to.args[0]));
}

// Whether each element of the list `from` keeps one as strict in `to`, and
// what `to` has besides is an exact value.
bool ElementsImply(const Matcher &to, const Matcher &from) {
  return KeepsEach(
      from.args, to.args,
      [](std::string_view a, std::string_view b) { return Implies(b, a); },
      [](std::string_view added) {
        std::optional<Matcher> matcher = ParseMatcher(added);
        return matcher && matcher->name == "Eq";
      });
}

// Whether matcher `to` is as strict as `from`: what it accepts `from`
// accepts, or both accept one exact value in the same place. A matcher that is
// not known here (Contains, AnyOf, Not) is as strict only as itself.
bool MatcherImplies(const Matcher &to, const Matcher &from) {
  // Matchers that hold when each argument does.
  constexpr std::string_view kOfEach[] = {
      "Pair",  "Key",      "Optional",  "Pointee",
      "Field", "Property", "FieldsAre", "IsOkAndHolds"};
  if (from.name == "Eq" && to.name == "Eq") {
    return from.args.size() == 1 && to.args.size() == 1 &&
           IsSameShape(from.args[0], to.args[0]);
  }
  if (HasItsText(from, to)) return true;
  if (from.name == "IsOk" && to.name == "IsOkAndHolds") return true;
  if (from.name == "Not" && to.name == "Eq") return IsAnotherValue(to, from);
  if (from.name != to.name) return false;
  if (from.name == "StatusIs") return StatusImplies(to, from);
  if (from.name == "ElementsAre" || from.name == "UnorderedElementsAre") {
    return ElementsImply(to, from);
  }
  return IsOneOf(from.name, kOfEach) && EachImplies(to, from);
}

bool Implies(std::string_view to_text, std::string_view from_text) {
  if (to_text == from_text) return true;
  std::optional<Matcher> to = ParseMatcher(to_text);
  std::optional<Matcher> from = ParseMatcher(from_text);
  if (!to || !from) return false;
  if (from->name == "AllOf") {
    return absl::c_all_of(from->args, [&](std::string_view part) {
      return Implies(to_text, part);
    });
  }
  if (to->name == "AllOf") {
    return absl::c_any_of(to->args, [&](std::string_view part) {
      return Implies(part, from_text);
    });
  }
  return MatcherImplies(*to, *from);
}
// NOLINTEND(misc-no-recursion)

// An assertion as a subject and the matcher it has to satisfy.
struct Claim {
  std::string subject;
  std::string matcher;
};

std::optional<Claim> ClaimOf(const AssertionCall &call) {
  constexpr std::string_view kEqual[] = {"EQ",
                                         "STREQ",
                                         "assertEqual",
                                         "assertListEqual",
                                         "assertDictEqual",
                                         "assertSequenceEqual",
                                         "assertTupleEqual"};
  std::string_view name = call.name;
  if (!absl::ConsumePrefix(&name, "EXPECT_")) {
    absl::ConsumePrefix(&name, "ASSERT_");
  }
  if (call.args.size() != 2) return std::nullopt;
  const std::string &subject = call.args[0];
  const std::string &value = call.args[1];
  if (name == "THAT") return Claim{.subject = subject, .matcher = value};
  if (IsOneOf(name, kEqual)) {
    return Claim{.subject = subject,
                 .matcher = absl::StrCat("Eq(", value, ")")};
  }
  if (name == "NE" || name == "assertNotEqual") {
    return Claim{.subject = subject,
                 .matcher = absl::StrCat("Not(Eq(", value, "))")};
  }
  return std::nullopt;
}

// The call with its two arguments swapped: an equality names its value on
// either side.
AssertionCall Swapped(AssertionCall call) {
  if (call.args.size() == 2 && !call.name.ends_with("_THAT")) {
    std::swap(call.args[0], call.args[1]);
  }
  return call;
}

// Whether the claim compares its subject with itself, which always holds.
bool IsOfItself(const Claim &claim) {
  std::optional<Matcher> matcher = ParseMatcher(claim.matcher);
  return matcher && matcher->name == "Eq" && matcher->args.size() == 1 &&
         matcher->args[0] == claim.subject;
}

// Whether every name in `text` is a constant's, a field's or a type's: it is
// one value whatever the code under test does.
bool IsAllFixed(std::string_view text) {
  for (size_t i = 0; i < text.size();) {
    char c = text[i];
    if (c == '"' || c == '\'') {
      i = LiteralEnd(text, i);
      continue;
    }
    size_t end = NameEnd(text, i);
    if (end == i) {
      ++i;
      continue;
    }
    std::string_view name = text.substr(i, end - i);
    std::string_view rest = text.substr(end);
    bool is_field = i > 0 && text[i - 1] == '.';
    bool is_scope = absl::StartsWith(rest, "::");
    bool is_type = absl::StartsWith(rest, "{") || absl::StartsWith(rest, "\"");
    bool is_text = name == "StrCat";
    if (!is_field && !is_scope && !is_type && !is_text && !IsFixed(name)) {
      return false;
    }
    i = end;
  }
  return true;
}

// Whether what `claim` tests may be its value and not its subject, so that
// another value is another test: the subject is fixed (`64`, `"Read"`), and
// the value is no literal.
bool MayTestItsValue(const Claim &claim) {
  std::optional<Matcher> matcher = ParseMatcher(claim.matcher);
  return IsAllFixed(claim.subject) && matcher && matcher->name == "Eq" &&
         absl::c_none_of(matcher->args, IsLiteralArg);
}

bool ClaimImplies(absl::optional_ref<const Claim> to,
                  absl::optional_ref<const Claim> from) {
  return to.has_value() && from.has_value() && to->subject == from->subject &&
         !IsOfItself(*to) && !MayTestItsValue(*from) &&
         Implies(to->matcher, from->matcher);
}

}  // namespace

bool IsAsStrict(const AssertionCall &from, const AssertionCall &to) {
  return ClaimImplies(ClaimOf(to), ClaimOf(from)) ||
         ClaimImplies(ClaimOf(Swapped(to)), ClaimOf(Swapped(from)));
}

}  // namespace dcfs
