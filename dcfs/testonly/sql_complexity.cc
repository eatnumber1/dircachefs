// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/sql_complexity.h"

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "dcfs/testonly/sql_text.h"

namespace dcfs {
namespace {

bool IsAny(const Token &t, std::initializer_list<std::string_view> words) {
  return std::ranges::any_of(
      words, [&](std::string_view word) { return Is(t, word); });
}

// The end of the construct that starts at `from`: the first token at its own
// depth that is `;`, one of `stops`, or a `)` that closes what holds it.
size_t SpanEnd(const std::vector<Token> &tokens, size_t from,
               std::initializer_list<std::string_view> stops) {
  int depth = 0;
  for (size_t j = from; j < tokens.size(); ++j) {
    if (tokens[j].text == "(") {
      ++depth;
    } else if (tokens[j].text == ")") {
      if (depth == 0) return j;
      --depth;
    } else if (depth == 0 &&
               (tokens[j].text == ";" || IsAny(tokens[j], stops))) {
      return j;
    }
  }
  return tokens.size();
}

std::string Spaced(const std::vector<Token> &tokens, size_t begin, size_t end) {
  std::vector<std::string_view> words;
  for (size_t i = begin; i < end; ++i) words.push_back(tokens[i].text);
  return absl::StrJoin(words, " ");
}

// `sql` without its `--` comments.
std::string WithoutComments(std::string_view sql) {
  std::vector<std::string_view> lines;
  for (std::string_view line : absl::StrSplit(sql, '\n')) {
    lines.push_back(line.substr(0, line.find("--")));
  }
  return absl::StrJoin(lines, "\n");
}

// The index of the `)` that closes the `(` at `open`.
size_t Closing(const std::vector<Token> &tokens, size_t open) {
  int depth = 0;
  for (size_t j = open; j < tokens.size(); ++j) {
    if (tokens[j].text == "(") ++depth;
    if (tokens[j].text == ")" && --depth == 0) return j;
  }
  return tokens.size() - 1;
}

// Reads the tokens of one text once, left to right, and notes the constructs.
class Scanner {
 public:
  explicit Scanner(std::string_view sql)
      : tokens_(Tokenize(WithoutComments(sql))),
        // In a trigger's header until BEGIN, where only WHEN starts a
        // condition.
        header_(tokens_.size() > 1 && Is(tokens_[0], "CREATE") &&
                Is(tokens_[1], "TRIGGER")) {}

  absl::btree_set<SqlConstruct> Run() {
    for (size_t i = 0; i < tokens_.size(); ++i) {
      if (!Parenthesis(i) && !ClauseBoundary(i)) Construct(i);
    }
    return std::move(found_);
  }

 private:
  void Add(std::string_view kind, size_t begin, size_t end) {
    found_.emplace(std::string(kind), Spaced(tokens_, begin, end));
  }

  bool NextIsAny(size_t i, std::initializer_list<std::string_view> words) {
    return i + 1 < tokens_.size() && IsAny(tokens_[i + 1], words);
  }

  // A `(`: a subquery if a SELECT, WITH or VALUES follows, and a level of its
  // own either way; a `)` goes back to the level around.
  bool Parenthesis(size_t i) {
    const Token &t = tokens_[i];
    if (t.text == "(") {
      outer_.push_back(condition_);
      if (NextIsAny(i, {"SELECT", "WITH", "VALUES"})) {
        Add("sub", i, Closing(tokens_, i) + 1);
        condition_ = false;
      }
      return true;
    }
    if (t.text != ")") return false;
    if (!outer_.empty()) {
      condition_ = outer_.back();
      outer_.pop_back();
    }
    return true;
  }

  // The words that end or start a clause: whether `i` is one.
  bool ClauseBoundary(size_t i) {
    const Token &t = tokens_[i];
    if (t.text == ";" || Is(t, "BEGIN")) {
      condition_ = false;
      header_ = header_ && !Is(t, "BEGIN");
    } else if (IsAny(t, {"SELECT", "FROM", "SET", "VALUES", "GROUP", "ORDER",
                         "LIMIT", "RETURNING", "WINDOW", "DO"})) {
      condition_ = false;
    } else if (IsAny(t, {"UNION", "INTERSECT", "EXCEPT"})) {
      condition_ = false;
      Add("compound", i,
          SpanEnd(tokens_, i + 1,
                  {"UNION", "INTERSECT", "EXCEPT", "ORDER", "LIMIT"}));
    } else if (Is(t, "WHERE") || Is(t, "HAVING")) {
      condition_ = true;
    } else if (Is(t, "ON")) {
      condition_ = !NextIsAny(i, {"CONFLICT"}) && !header_;
    } else {
      return false;
    }
    return true;
  }

  // A JOIN, a CASE branch, a BETWEEN and an AND or an OR of a condition.
  void Construct(size_t i) {
    const Token &t = tokens_[i];
    if (Is(t, "JOIN")) {
      condition_ = false;
      Add("join", i, SpanEnd(tokens_, i + 1, {"ON", "USING"}));
    } else if (Is(t, "WHEN")) {
      When(i);
    } else if (Is(t, "BETWEEN")) {
      between_ = condition_;
    } else if (IsAny(t, {"AND", "OR"}) && condition_) {
      Conjunction(i);
    }
  }

  void When(size_t i) {
    if (header_) {
      condition_ = true;
    } else {
      Add("case", i, SpanEnd(tokens_, i + 1, {"WHEN", "ELSE", "END"}));
    }
  }

  // An AND or an OR, but not the AND a BETWEEN waits for.
  void Conjunction(size_t i) {
    if (between_ && Is(tokens_[i], "AND")) {
      between_ = false;
      return;
    }
    Add("cond", i,
        SpanEnd(tokens_, i + 1,
                {"AND", "OR", "ORDER", "GROUP", "LIMIT", "RETURNING", "ON",
                 "JOIN", "BEGIN", "THEN", "UNION", "INTERSECT", "EXCEPT"}));
  }

  std::vector<Token> tokens_;
  bool header_;
  bool condition_ = false;   // in a WHERE, an ON, a HAVING or a trigger's WHEN
  bool between_ = false;     // a BETWEEN waits for its AND
  std::vector<bool> outer_;  // `condition_` of the levels around
  absl::btree_set<SqlConstruct> found_;
};

}  // namespace

absl::btree_set<SqlConstruct> SqlConstructs(std::string_view sql) {
  return Scanner(sql).Run();
}

int SqlComplexity(const std::vector<std::string_view> &texts) {
  absl::btree_set<SqlConstruct> all;
  for (std::string_view text : texts) {
    all.merge(SqlConstructs(text));
  }
  return static_cast<int>(all.size());
}

}  // namespace dcfs
