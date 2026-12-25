// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_SQL_TEXT_H_
#define DCFS_TESTONLY_SQL_TEXT_H_

// The reading of a statement's text that the exhaustive tests make their
// mutants of (sql_exhaustive.cc) and the complexity of a statement is
// counted from (sql_complexity.h): its tokens. No parser: a word, a quoted
// string, a parameter with its number, or a sign.

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dcfs {

struct Token {
  std::string text;
  size_t begin = 0;
};

std::vector<Token> Tokenize(std::string_view sql);

// Whether the token is the word, in any case.
bool Is(const Token &t, std::string_view word);

// Whether the token is a quoted string or a number.
bool IsLiteral(const Token &t);

// The column a word names, without its table's alias.
std::string_view Unqualified(std::string_view word);

// Where the conjunct that starts at `begin` ends, or nothing if it is part of
// a disjunction (dropping it is not a clause dropped).
std::optional<size_t> ConjunctEnd(const std::vector<Token> &tokens,
                                  size_t begin);

// The terms of the ORDER BY at `at`, as [first, last) token ranges.
std::vector<std::pair<size_t, size_t>> OrderTerms(
    const std::vector<Token> &tokens, size_t at);

}  // namespace dcfs

#endif  // DCFS_TESTONLY_SQL_TEXT_H_
