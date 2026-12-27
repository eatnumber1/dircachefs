// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/style/cxx_text.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

// A comment or a literal: text[begin, end).
struct Span {
  size_t begin = 0;
  size_t end = 0;
  bool comment = false;
};

// The end of the first `needle` of `text` at or after `from`, or of `text`.
size_t PastNext(std::string_view text, std::string_view needle, size_t from) {
  size_t found = text.find(needle, from);
  return found == std::string_view::npos ? text.size() : found + needle.size();
}

// The end of the line that holds `from`, its newline left out.
size_t LineEnd(std::string_view text, size_t from) {
  return std::min(text.find('\n', from), text.size());
}

// The end of the `//` comment at `begin`: a backslash at the end of a line
// continues it.
size_t LineCommentEnd(std::string_view text, size_t begin) {
  size_t end = LineEnd(text, begin);
  while (end < text.size() && text[end - 1] == '\\') {
    end = LineEnd(text, end + 1);
  }
  return end;
}

// The end of the literal whose quote is at `begin`; an unclosed one ends with
// its line.
size_t QuotedEnd(std::string_view text, size_t begin) {
  size_t at = begin + 1;
  while (at < text.size() && text[at] != text[begin] && text[at] != '\n') {
    at += text[at] == '\\' ? 2 : 1;
  }
  return std::min(at + 1, text.size());
}

// The end of the string literal whose quote is at `begin`.
size_t StringEnd(std::string_view text, size_t begin) {
  static const absl::NoDestructor<RE2> kRawString(
      R"re("([^ ()\\\t\v\f\n]{0,16})\()re");
  std::string_view rest = text.substr(begin);
  std::string delimiter;
  if (begin > 0 && text[begin - 1] == 'R' &&
      RE2::Consume(&rest, *kRawString, &delimiter)) {
    return PastNext(text, absl::StrCat(")", delimiter, "\""), begin);
  }
  return QuotedEnd(text, begin);
}

// Whether the `'` at `at` separates the digits of a number.
bool SeparatesDigits(std::string_view text, size_t at) {
  return at > 0 &&
         absl::ascii_isalnum(static_cast<unsigned char>(text[at - 1]));
}

// The comment or literal that begins at `at`, if one does.
std::optional<Span> SpanAt(std::string_view text, size_t at) {
  if (text.substr(at, 2) == "//") {
    return Span{.begin = at, .end = LineCommentEnd(text, at), .comment = true};
  }
  if (text.substr(at, 2) == "/*") {
    return Span{
        .begin = at, .end = PastNext(text, "*/", at + 2), .comment = true};
  }
  if (text[at] == '"') {
    return Span{.begin = at, .end = StringEnd(text, at), .comment = false};
  }
  if (text[at] == '\'' && !SeparatesDigits(text, at)) {
    return Span{.begin = at, .end = QuotedEnd(text, at), .comment = false};
  }
  return std::nullopt;
}

std::vector<Span> Spans(std::string_view text) {
  std::vector<Span> spans;
  size_t at = 0;
  while (at < text.size()) {
    std::optional<Span> span = SpanAt(text, at);
    if (span.has_value()) {
      spans.push_back(*span);
    }
    at = span.has_value() ? span->end : at + 1;
  }
  return spans;
}

enum class Blank { kComments, kCommentsAndLiterals };

std::string WithBlanks(std::string_view text, Blank blank) {
  std::string blanked(text);
  for (const Span &span : Spans(text)) {
    if (blank == Blank::kComments && !span.comment) {
      continue;
    }
    for (size_t at = span.begin; at < span.end; ++at) {
      if (blanked[at] != '\n') {
        blanked[at] = ' ';
      }
    }
  }
  return blanked;
}

}  // namespace

std::string CodeText(std::string_view text) {
  return WithBlanks(text, Blank::kCommentsAndLiterals);
}

std::string WithoutComments(std::string_view text) {
  return WithBlanks(text, Blank::kComments);
}

std::vector<CxxComment> CxxComments(std::string_view text) {
  std::vector<CxxComment> comments;
  int line = 1;
  size_t counted = 0;
  for (const Span &span : Spans(text)) {
    line += static_cast<int>(
        absl::c_count(text.substr(counted, span.begin - counted), '\n'));
    counted = span.begin;
    if (span.comment) {
      comments.push_back({.line = line,
                          .text = std::string(
                              text.substr(span.begin, span.end - span.begin))});
    }
  }
  return comments;
}

std::optional<size_t> ClosingOffset(std::string_view code, size_t start,
                                    char opener, char closer) {
  int depth = 0;
  for (size_t at = start; at < code.size(); ++at) {
    if (code[at] == opener) {
      ++depth;
    } else if (code[at] == closer && --depth == 0) {
      return at;
    }
  }
  return std::nullopt;
}

}  // namespace dcfs
