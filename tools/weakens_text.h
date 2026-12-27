// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The tokens of a C++, Python or Starlark text that the weakens check reads:
// where a literal, a number or a name ends (tools/weakens.h).
#ifndef DCFS_TOOLS_WEAKENS_TEXT_H_
#define DCFS_TOOLS_WEAKENS_TEXT_H_

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace dcfs {

// A literal that may span lines: what closes it, and where its body starts.
struct LongLiteral {
  std::string closer;
  size_t body = 0;
};

// The literal that may span lines whose opening quote is `text[i]`: a C++ raw
// string literal (closed by )delim") or a Python triple-quoted string (closed
// by the same three quotes), or none.
std::optional<LongLiteral> LongLiteralAt(std::string_view text, size_t i);

// The end of the string or char literal that starts at `text[i]`: the closing
// quote (a backslash escapes the next character; a LongLiteralAt runs to its
// closer), or the end of the text when the literal is not closed.
size_t LiteralEnd(std::string_view text, size_t i);

// The end of the numeric literal that starts at `text[i]`: hex or decimal,
// with its digit separators, and the u/U/l/L/f/F suffixes. A name such as u8
// is read whole by NameEnd, so a quote after it opens a char literal.
size_t NumberEnd(std::string_view text, size_t i);

// The end of the name (letters, digits and `_`) that starts at `text[i]`.
size_t NameEnd(std::string_view text, size_t i);

// Whether `arg` is only literals: one number (a minus sign before it
// allowed), or one or several adjacent string or char literals.
bool IsLiteralArg(std::string_view arg);

}  // namespace dcfs

#endif  // DCFS_TOOLS_WEAKENS_TEXT_H_
