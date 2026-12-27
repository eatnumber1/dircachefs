// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/tla_junctions.h"

#include <cstddef>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "tools/mutation/tla_module.h"

namespace dcfs {
namespace {

// The tokens [start, end).
struct TokenRange {
  size_t start = 0;
  size_t end = 0;
};

struct BulletedList {
  std::string_view op;
  std::vector<size_t> bullets = {};
  std::vector<TokenRange> items = {};
};

bool IsJunction(const TlaToken &token) {
  return token.text == kTlaAnd || token.text == kTlaOr;
}

// Whether a first bullet may follow the token on its line.
bool MayPrecedeBullet(std::string_view token) {
  static const absl::NoDestructor<absl::btree_set<std::string_view>> kBefore(
      {"==", "IN", "THEN", "ELSE", "=>", "<=>", ":", "(", "[", "{", "<<", ",",
       "~", "->", "|->", kTlaAnd, kTlaOr, "OTHER", "CASE"});
  return kBefore->contains(token);
}

// Whether the token, beside a chain, binds looser than the chain's operators
// or ends where only the grammar knows.
bool BindsLooser(std::string_view token) {
  static const absl::NoDestructor<absl::btree_set<std::string_view>> kLoose(
      {"IF",     "THEN",   "ELSE", "LET",     "IN",        "CASE",  "\\E",
       "\\A",    "\\EE",   "\\AA", "CHOOSE",  "=>",        "<=>",   "==",
       "EXCEPT", "LAMBDA", "~>",   "\\equiv", "\\implies", "OTHER", "[]",
       "<>",     ":",      "|->",  "->"});
  return kLoose->contains(token);
}

class JunctionFinder {
 public:
  JunctionFinder(const TlaModule &module, const TlaDefinition &definition)
      : tokens_(module.tokens()), definition_(definition) {}

  std::vector<TlaJunction> Find() {
    std::vector<TokenRange> ranges = {
        {.start = definition_.body, .end = definition_.end}};
    std::vector<TlaJunction> junctions;
    for (BulletedList &list : FindLists()) {
      ranges.insert(ranges.end(), list.items.begin(), list.items.end());
      if (list.items.size() < 2) continue;
      TlaJunction junction = {.op = list.op,
                              .operators = std::move(list.bullets),
                              .bulleted = true};
      for (TokenRange item : list.items) {
        junction.operands.push_back(BytesOf(item));
      }
      junctions.push_back(std::move(junction));
    }
    AddBracketContents(ranges);
    for (TokenRange range : ranges) {
      std::optional<TlaJunction> chain = ChainIn(range);
      if (chain.has_value()) junctions.push_back(*std::move(chain));
    }
    return junctions;
  }

 private:
  TlaSpan BytesOf(TokenRange range) const {
    return {.start = tokens_[range.start].start,
            .end = tokens_[range.end - 1].end};
  }

  bool StartsList(size_t at) const {
    return IsJunction(tokens_[at]) && !bullets_.contains(at) &&
           (tokens_[at].first || MayPrecedeBullet(tokens_[at - 1].text));
  }

  // Whether the token is where the list of `bullet` ends.
  static bool EndsList(const TlaToken &token, const TlaToken &bullet) {
    if (token.depth < bullet.depth) return true;
    if (!token.first || token.column > bullet.column) return false;
    return token.column < bullet.column ||
           (token.depth == bullet.depth && token.text != bullet.text);
  }

  // The list whose first bullet is at `first`.
  BulletedList ListAt(size_t first) const {
    const TlaToken &bullet = tokens_[first];
    BulletedList list = {.op = bullet.text};
    list.bullets.push_back(first);
    size_t end = first + 1;
    for (; end < definition_.end && !EndsList(tokens_[end], bullet); ++end) {
      if (IsNextBullet(tokens_[end], bullet)) list.bullets.push_back(end);
    }
    for (size_t i = 0; i < list.bullets.size(); ++i) {
      TokenRange item = {
          .start = list.bullets[i] + 1,
          .end = i + 1 < list.bullets.size() ? list.bullets[i + 1] : end};
      if (item.start < item.end) list.items.push_back(item);
    }
    return list;
  }

  static bool IsNextBullet(const TlaToken &token, const TlaToken &bullet) {
    return token.first && token.column == bullet.column &&
           token.depth == bullet.depth;
  }

  std::vector<BulletedList> FindLists() {
    std::vector<BulletedList> lists;
    for (size_t i = definition_.body; i < definition_.end; ++i) {
      if (!StartsList(i)) continue;
      lists.push_back(ListAt(i));
      bullets_.insert(lists.back().bullets.begin(), lists.back().bullets.end());
    }
    return lists;
  }

  void AddBracketContents(std::vector<TokenRange> &ranges) const {
    for (size_t open = definition_.body; open < definition_.end; ++open) {
      if (!OpensBracket(tokens_[open])) continue;
      ranges.push_back({.start = open + 1,
                        .end = ClosingBracket(tokens_, open, definition_.end)});
    }
  }

  // The operators of the chain that the range is, or none.
  std::vector<size_t> ChainOperators(TokenRange range) const {
    std::vector<size_t> operators;
    for (size_t i = range.start; i < range.end; ++i) {
      const TlaToken &token = tokens_[i];
      if (token.depth != tokens_[range.start].depth) continue;
      if (BindsLooser(token.text)) return {};
      if (!IsJunction(token)) continue;
      if (bullets_.contains(i)) return {};
      if (!operators.empty() && tokens_[operators[0]].text != token.text) {
        return {};
      }
      operators.push_back(i);
    }
    return operators;
  }

  std::optional<TlaJunction> ChainIn(TokenRange range) const {
    std::vector<size_t> operators = ChainOperators(range);
    if (operators.empty()) return std::nullopt;
    TlaJunction chain = {.op = tokens_[operators[0]].text,
                         .operators = operators};
    operators.push_back(range.end);
    size_t start = range.start;
    for (size_t end : operators) {
      if (start >= end) return std::nullopt;
      chain.operands.push_back(BytesOf({.start = start, .end = end}));
      start = end + 1;
    }
    return chain;
  }

  const std::vector<TlaToken> &tokens_;
  const TlaDefinition &definition_;
  absl::btree_set<size_t> bullets_;
};

}  // namespace

std::vector<TlaJunction> TlaJunctions(const TlaModule &module,
                                      const TlaDefinition &definition) {
  return JunctionFinder(module, definition).Find();
}

}  // namespace dcfs
