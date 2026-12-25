// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/sql_text.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"

namespace dcfs {
namespace {

bool IsWordCharacter(char c) {
  return absl::ascii_isalnum(static_cast<unsigned char>(c)) || c == '_' ||
         c == '.' || c == '$';
}

bool IsDigit(char c) {
  return absl::ascii_isdigit(static_cast<unsigned char>(c));
}

// Where the token that starts at `begin` ends.
size_t TokenEnd(std::string_view sql, size_t begin) {
  char c = sql[begin];
  size_t i = begin + 1;
  if (c == '\'') {
    i = std::min(sql.find('\'', i), sql.size() - 1);
    return i + 1;
  }
  bool word = IsWordCharacter(c);
  while (i < sql.size() &&
         ((word && IsWordCharacter(sql[i])) || (c == '?' && IsDigit(sql[i])))) {
    ++i;
  }
  bool pair = !word && c != '?' && i < sql.size() &&
              (sql[i] == '=' || (c == '<' && sql[i] == '>'));
  return pair ? i + 1 : i;
}

}  // namespace

std::vector<Token> Tokenize(std::string_view sql) {
  std::vector<Token> tokens;
  size_t begin = 0;
  while (begin < sql.size()) {
    if (absl::ascii_isspace(static_cast<unsigned char>(sql[begin]))) {
      ++begin;
      continue;
    }
    size_t end = TokenEnd(sql, begin);
    tokens.push_back(Token{.text = std::string(sql.substr(begin, end - begin)),
                           .begin = begin});
    begin = end;
  }
  return tokens;
}

bool Is(const Token &t, std::string_view word) {
  return absl::EqualsIgnoreCase(t.text, word);
}

bool IsLiteral(const Token &t) {
  return !t.text.empty() && (t.text.front() == '\'' || IsDigit(t.text.front()));
}

// The column a word names, without its table's alias.
std::string_view Unqualified(std::string_view word) {
  size_t dot = word.rfind('.');
  return word.substr(dot == std::string_view::npos ? 0 : dot + 1);
}

// Where the conjunct that starts at `begin` ends, or the end of the tokens if
// it is part of a disjunction (dropping it is not a clause dropped).
std::optional<size_t> ConjunctEnd(const std::vector<Token> &tokens,
                                  size_t begin) {
  int depth = 0;
  for (size_t j = begin; j < tokens.size(); ++j) {
    if (tokens[j].text == "(") {
      ++depth;
    } else if (tokens[j].text == ")" && depth-- == 0) {
      return j;
    }
    bool ends =
        depth == 0 && (Is(tokens[j], "AND") || Is(tokens[j], "ORDER") ||
                       Is(tokens[j], "GROUP") || Is(tokens[j], "LIMIT") ||
                       Is(tokens[j], "WHERE"));
    if (ends) {
      return j;
    }
    if (depth == 0 && Is(tokens[j], "OR")) {
      return std::nullopt;
    }
  }
  return tokens.size();
}

// The terms of the ORDER BY at `at`, as [first, last) token ranges.
std::vector<std::pair<size_t, size_t>> OrderTerms(
    const std::vector<Token> &tokens, size_t at) {
  size_t end = at + 2;
  while (end < tokens.size() && !Is(tokens[end], "LIMIT") &&
         tokens[end].text != ")") {
    ++end;
  }
  std::vector<std::pair<size_t, size_t>> terms;
  size_t first = at + 2;
  for (size_t j = first; j <= end; ++j) {
    if (j == end || tokens[j].text == ",") {
      terms.emplace_back(first, j);
      first = j + 1;
    }
  }
  return terms;
}

}  // namespace dcfs
