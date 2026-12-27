// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/weakens_text.h"

#include <cstddef>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>

#include "absl/algorithm/container.h"
#include "absl/functional/function_ref.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"

namespace dcfs {
namespace {

// Whether the quote at `text[i]` opens a C++ raw string literal: an R right
// before it, alone or after an encoding prefix (u8, u, U or L), that is not
// the end of a longer name.
bool IsRawQuote(std::string_view text, size_t i) {
  if (i == 0 || text[i - 1] != 'R') return false;
  std::string_view before = text.substr(0, i - 1);
  return absl::c_any_of(
      std::initializer_list<std::string_view>{"u8", "u", "U", "L", ""},
      [before](std::string_view prefix) {
        if (!absl::EndsWith(before, prefix)) return false;
        std::string_view rest = before.substr(0, before.size() - prefix.size());
        if (rest.empty()) return true;
        char c = rest.back();
        return !absl::ascii_isalnum(static_cast<unsigned char>(c)) && c != '_';
      });
}

// The delimiter of the raw string literal whose opening quote is `text[i]`
// (R"delim(...)delim": at most 16 characters, none a space, a parenthesis or
// a backslash; C++23 [lex.string]), or none when `text[i]` does not open one.
std::optional<std::string_view> RawDelimiter(std::string_view text, size_t i) {
  constexpr size_t kMaxDelimiter = 16;
  if (text[i] != '"' || !IsRawQuote(text, i)) return std::nullopt;
  size_t open = text.find('(', i + 1);
  if (open == std::string_view::npos || open - i - 1 > kMaxDelimiter) {
    return std::nullopt;
  }
  std::string_view delimiter = text.substr(i + 1, open - i - 1);
  if (delimiter.find_first_of(" )\\\t\v\f\n") != std::string_view::npos) {
    return std::nullopt;
  }
  return delimiter;
}

// Whether `c` is a suffix of a numeric literal: u/U/l/L/f/F.
bool IsNumberSuffix(char c) {
  return c == 'u' || c == 'U' || c == 'l' || c == 'L' || c == 'f' || c == 'F';
}

// Whether `text[i]` starts a hex literal: the 0x or 0X.
bool IsHexStart(std::string_view text, size_t i) {
  return i + 1 < text.size() && text[i] == '0' &&
         (text[i + 1] == 'x' || text[i + 1] == 'X');
}

// The end of the run of digits that starts at `text[i]`, `is_digit` saying
// which characters are digits: a `'` between two digits is a separator
// (1'000, 0xDEAD'BEEF), part of the run.
size_t DigitsEnd(std::string_view text, size_t i,
                 absl::FunctionRef<bool(unsigned char)> is_digit) {
  auto digit_at = [&](size_t k) {
    return k < text.size() && is_digit(static_cast<unsigned char>(text[k]));
  };
  auto separator_at = [&](size_t k) {
    // Inside a run the character before a quote is a digit, so only the
    // digit after it is checked; 0x'1, invalid in C++ and Python, reads as one
    // number.
    return k < text.size() && text[k] == '\'' && digit_at(k + 1);
  };
  while (digit_at(i) || separator_at(i)) {
    ++i;
  }
  return i;
}

// The end of the decimal literal that starts at `text[i]`: the digits, and
// the digits after a decimal point.
size_t DecimalEnd(std::string_view text, size_t i) {
  i = DigitsEnd(text, i, absl::ascii_isdigit);
  if (i < text.size() && text[i] == '.') {
    i = DigitsEnd(text, i + 1, absl::ascii_isdigit);
  }
  return i;
}

}  // namespace

std::optional<LongLiteral> LongLiteralAt(std::string_view text, size_t i) {
  if (std::optional<std::string_view> delimiter = RawDelimiter(text, i)) {
    return LongLiteral{.closer = absl::StrCat(")", *delimiter, "\""),
                       .body = i + delimiter->size() + 2};
  }
  for (std::string_view quotes : {R"(""")", "'''"}) {
    if (text.substr(i).starts_with(quotes)) {
      return LongLiteral{.closer = std::string(quotes),
                         .body = i + quotes.size()};
    }
  }
  return std::nullopt;
}

size_t LiteralEnd(std::string_view text, size_t i) {
  if (std::optional<LongLiteral> literal = LongLiteralAt(text, i)) {
    size_t close = text.find(literal->closer, literal->body);
    return close == std::string_view::npos ? text.size()
                                           : close + literal->closer.size();
  }
  size_t j = i + 1;
  while (j < text.size()) {
    if (text[j] == '\\') {
      j += 2;
      continue;
    }
    if (text[j] == text[i]) break;
    ++j;
  }
  return j < text.size() ? j + 1 : text.size();
}

size_t NumberEnd(std::string_view text, size_t i) {
  size_t j = 0;
  if (IsHexStart(text, i)) {
    j = DigitsEnd(text, i + 2, absl::ascii_isxdigit);
  } else {
    j = DecimalEnd(text, i);
  }
  while (j < text.size() && IsNumberSuffix(text[j])) {
    ++j;
  }
  return j;
}

size_t NameEnd(std::string_view text, size_t i) {
  size_t j = i;
  while (j < text.size() &&
         (absl::ascii_isalnum(static_cast<unsigned char>(text[j])) ||
          text[j] == '_')) {
    ++j;
  }
  return j;
}

bool IsLiteralArg(std::string_view arg) {
  arg = absl::StripAsciiWhitespace(arg);
  if (arg.starts_with('-')) {
    arg = absl::StripLeadingAsciiWhitespace(arg.substr(1));
  }
  if (arg.find_first_of("0123456789") == 0) {
    return NumberEnd(arg, 0) == arg.size();
  }
  bool any = false;
  while (!arg.empty()) {
    constexpr size_t kMaxPrefix = 3;  // u8R at most
    // A literal's quote, after at most an encoding or raw prefix.
    size_t quote = arg.find_first_of("\"'");
    if (quote > kMaxPrefix || arg.substr(0, quote).find_first_not_of(
                                  "uU8LRbBr") != std::string_view::npos) {
      return false;
    }
    arg.remove_prefix(LiteralEnd(arg, quote));
    arg = absl::StripLeadingAsciiWhitespace(arg);
    any = true;
  }
  return any;
}

}  // namespace dcfs
