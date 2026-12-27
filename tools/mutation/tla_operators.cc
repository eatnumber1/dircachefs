// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/tla_operators.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "tools/mutation/mutant.h"
#include "tools/mutation/tla_junctions.h"
#include "tools/mutation/tla_module.h"
#include "tools/mutation/tla_rules.h"

namespace dcfs {
namespace {

// The definition whose calls the durability operator changes: its second
// argument is whether the commit is durable.
constexpr std::string_view kCommit = "Commit";

using Labels = absl::btree_map<std::string_view, std::string_view>;

// The operator that a comparison becomes, or nothing.
std::string_view OtherComparison(std::string_view token) {
  static const absl::NoDestructor<
      absl::btree_map<std::string_view, std::string_view>>
      kOthers({{"<", "<="},
               {"<=", "<"},
               {">", ">="},
               {">=", ">"},
               {"=<", "<"},
               {"\\leq", "<"},
               {"\\geq", ">"},
               {"\\le", "<"},
               {"\\ge", ">"},
               {"=", "#"},
               {"#", "="},
               {"/=", "="}});
  auto other = kOthers->find(token);
  return other == kOthers->end() ? "" : other->second;
}

// How far the label of `!.pc = "X"` and of `At(p, "X")` is from their start.
constexpr size_t kLabelOffset = 4;

bool SetsPc(std::span<const TlaToken> tokens, size_t at) {
  return at + kLabelOffset < tokens.size() && tokens[at].text == "!" &&
         tokens[at + 1].text == "." && tokens[at + 2].text == "pc" &&
         tokens[at + kLabelOffset - 1].text == "=" &&
         tokens[at + kLabelOffset].text.starts_with('"');
}

bool TestsPc(std::span<const TlaToken> tokens, size_t at) {
  return at + kLabelOffset < tokens.size() && tokens[at].text == "At" &&
         tokens[at + 1].text == "(" &&
         tokens[at + kLabelOffset].text.starts_with('"');
}

std::span<const TlaToken> TokensOf(const TlaModule &module,
                                   const TlaDefinition &definition) {
  return std::span(module.tokens())
      .subspan(definition.body, definition.end - definition.body);
}

// The label that each step `At(p, "X")` moves to, if that is one label.
Labels PcSuccessors(const TlaModule &module) {
  Labels successors;
  auto label = [&module](const TlaToken &token) {
    return module.source().substr(token.start, token.end - token.start);
  };
  for (const TlaDefinition &definition : module.definitions()) {
    std::span<const TlaToken> tokens = TokensOf(module, definition);
    std::string_view step;
    absl::btree_set<std::string_view> next;
    for (size_t i = 0; i < tokens.size(); ++i) {
      if (TestsPc(tokens, i)) step = label(tokens[i + kLabelOffset]);
      if (SetsPc(tokens, i)) next.insert(label(tokens[i + kLabelOffset]));
    }
    if (!step.empty() && next.size() == 1) {
      successors.insert_or_assign(step, *next.begin());
    }
  }
  return successors;
}

// The mutants of one definition.
class DefinitionMutants {
 public:
  DefinitionMutants(const TlaModule &module, const TlaDefinition &definition,
                    const absl::btree_set<std::string> &effectful,
                    std::span<const std::vector<std::string>> sets,
                    const Labels &successors)
      : module_(module),
        definition_(definition),
        effectful_(effectful),
        sets_(sets),
        successors_(successors),
        tokens_(TokensOf(module, definition)) {}

  // Where two operators make one change, the first of them here has it.
  std::vector<Mutant> Find() && {
    for (const TlaJunction &junction : TlaJunctions(module_, definition_)) {
      AddOperands(junction);
      AddSwap(junction);
    }
    for (size_t i = 0; i < tokens_.size(); ++i) {
      if (tokens_[i].text == "IF") AddCondition(i);
    }
    for (size_t i = 0; i < tokens_.size(); ++i) {
      if (tokens_[i].text == kCommit) AddDurability(i);
    }
    for (size_t i = 0; i < tokens_.size(); ++i) AddToken(i);
    for (size_t i = 0; i < tokens_.size(); ++i) {
      if (tokens_[i].text == "<<") AddTuple(i);
      if (SetsPc(tokens_, i)) AddSkippedStep(tokens_[i + kLabelOffset]);
    }
    return std::move(mutants_);
  }

 private:
  std::string_view Text(TlaSpan span) const {
    return module_.source().substr(span.start, span.end - span.start);
  }

  static TlaSpan SpanOf(const TlaToken &token) {
    return {.start = token.start, .end = token.end};
  }

  void Add(std::string_view operator_name, std::string_view detail,
           TlaSpan span, std::string replacement) {
    std::string_view before = Text(span);
    if (before == replacement) return;
    mutants_.push_back({.operator_name = std::string(operator_name),
                        .op = std::string(detail),
                        .start = span.start,
                        .end = span.end,
                        .replacement = std::move(replacement),
                        .before = std::string(before)});
  }

  void AddChange(std::string_view operator_name, TlaSpan span,
                 std::string_view shown, std::string_view replacement) {
    Add(operator_name,
        absl::StrCat(operator_name, " ", shown, " -> ", replacement), span,
        std::string(replacement));
  }

  // Whether the span has no effect.
  bool IsPure(TlaSpan span) const {
    std::string_view masked =
        module_.masked().substr(span.start, span.end - span.start);
    return !absl::StrContains(masked, '\'') &&
           absl::c_none_of(TlaWords(masked), [&](std::string_view word) {
             return word == "UNCHANGED" || effectful_.contains(word);
           });
  }

  // Whether the span is a bulleted list, which has mutants of its own.
  bool IsList(TlaSpan span) const {
    std::string_view masked = module_.masked().substr(span.start);
    return masked.starts_with(kTlaAnd) || masked.starts_with(kTlaOr);
  }

  void AddOperands(const TlaJunction &junction) {
    bool conjunction = junction.op == kTlaAnd;
    std::string_view drop =
        effectful_.contains(definition_.name) ? "drop-guard" : "drop-conjunct";
    for (TlaSpan operand : junction.operands) {
      if (IsList(operand)) continue;
      if (IsPure(operand)) {
        Add("negate", conjunction ? "negate-conjunct" : "negate-disjunct",
            operand, absl::StrCat("~(", Text(operand), ")"));
        if (conjunction) Add(drop, drop, operand, "TRUE");
      }
      if (!conjunction) Add("drop-disjunct", "drop-disjunct", operand, "FALSE");
    }
  }

  // Each operator of the junction becomes the other one, all at once: `a /\ b
  // \/ c` is no TLA+.
  void AddSwap(const TlaJunction &junction) {
    if (!IsPure({.start = junction.operands.front().start,
                 .end = junction.operands.back().end})) {
      return;
    }
    std::string_view other = junction.op == kTlaAnd ? kTlaOr : kTlaAnd;
    const std::vector<TlaToken> &tokens = module_.tokens();
    TlaSpan span = {.start = junction.bulleted
                                 ? tokens[junction.operators.front()].start
                                 : junction.operands.front().start,
                    .end = junction.operands.back().end};
    std::string swapped;
    size_t copied = span.start;
    for (size_t at : junction.operators) {
      absl::StrAppend(&swapped,
                      Text({.start = copied, .end = tokens[at].start}), other);
      copied = tokens[at].end;
    }
    absl::StrAppend(&swapped, Text({.start = copied, .end = span.end}));
    Add("swap-junction",
        absl::StrCat("swap-junction ", junction.op, " -> ", other), span,
        std::move(swapped));
  }

  // The condition of the IF at `at`.
  void AddCondition(size_t at) {
    int nested = 0;
    size_t then = at + 1;
    for (; then < tokens_.size(); ++then) {
      if (tokens_[then].text == "IF") ++nested;
      if (tokens_[then].text == "THEN" && nested-- == 0) break;
    }
    if (then >= tokens_.size() || then == at + 1) return;
    TlaSpan condition = {.start = tokens_[at + 1].start,
                         .end = tokens_[then - 1].end};
    if (IsList(condition) || !IsPure(condition)) return;
    Add("negate", "negate-if", condition,
        absl::StrCat("~(", Text(condition), ")"));
  }

  // The elements between the bracket at `open` and the one that closes it.
  // Nothing if it is not closed or if an element has no token.
  std::vector<TlaSpan> Elements(size_t open) const {
    int depth = tokens_[open].depth;
    std::vector<TlaSpan> elements;
    size_t start = open + 1;
    for (size_t i = start; i < tokens_.size(); ++i) {
      bool closes = ClosesBracket(tokens_[i]) && tokens_[i].depth == depth;
      bool separates = tokens_[i].text == "," && tokens_[i].depth == depth + 1;
      if (!closes && !separates) continue;
      if (start == i) return {};
      elements.push_back(
          {.start = tokens_[start].start, .end = tokens_[i - 1].end});
      if (closes) return elements;
      start = i + 1;
    }
    return {};
  }

  // The Commit at `at`, if it is a call.
  void AddDurability(size_t at) {
    if (definition_.name == kCommit || at + 1 >= tokens_.size() ||
        tokens_[at + 1].text != "(") {
      return;
    }
    std::vector<TlaSpan> arguments = Elements(at + 1);
    if (arguments.size() != 2) return;
    constexpr size_t kShownBytes = 20;
    std::string_view durable = Text(arguments[1]);
    AddChange("durability", arguments[1],
              OneSpaced(durable).substr(0, kShownBytes),
              durable == "FALSE" ? "TRUE" : "FALSE");
  }

  // Whether the `=` at `at` is that of `x' = e` or of a path `!.f[k] = v`.
  bool Assigns(size_t at) const {
    if (at == 0) return false;
    if (tokens_[at - 1].text == "'") return true;
    int depth = tokens_[at].depth;
    size_t start = at;  // of what is left of the `=`, at its depth
    while (start > 0 && !StartsPath(tokens_[start - 1], depth)) {
      const TlaToken &token = tokens_[start - 1];
      if (token.text == "=") return false;
      start = ClosesBracket(token) ? OpeningBracket(start - 1) : start - 1;
    }
    return tokens_[start].text == "!";
  }

  // Whether a path of an EXCEPT at `depth` can be right of the token.
  static bool StartsPath(const TlaToken &token, int depth) {
    return token.depth < depth || token.text == "," || token.text == "EXCEPT";
  }

  // Where the bracket is that the one at `close` closes, or 0.
  size_t OpeningBracket(size_t close) const {
    for (size_t open = close; open > 0; --open) {
      if (OpensBracket(tokens_[open]) &&
          tokens_[open].depth == tokens_[close].depth) {
        return open;
      }
    }
    return 0;
  }

  void AddToken(size_t at) {
    const TlaToken &token = tokens_[at];
    std::string_view comparison = OtherComparison(token.text);
    if (!comparison.empty()) {
      if (token.text != "=" || !Assigns(at)) {
        AddChange("relational", SpanOf(token), token.text, comparison);
      }
    } else if (absl::ascii_isdigit(
                   static_cast<unsigned char>(token.text.front()))) {
      AddNumber(at);
    } else if (token.text == "TRUE" || token.text == "FALSE") {
      AddChange("constant", SpanOf(token), token.text,
                token.text == "TRUE" ? "FALSE" : "TRUE");
    } else {
      AddMember(token);
    }
  }

  // The number at `at`, but neither a bound of a range nor an index alone.
  void AddNumber(size_t at) {
    std::string_view before = at > 0 ? tokens_[at - 1].text : "";
    std::string_view after =
        at + 1 < tokens_.size() ? tokens_[at + 1].text : "";
    if (before == ".." || after == ".." || (before == "[" && after == "]")) {
      return;
    }
    const TlaToken &token = tokens_[at];
    int64_t number = 0;
    if (!absl::SimpleAtoi(token.text, &number)) return;
    AddChange("constant", SpanOf(token), token.text, absl::StrCat(number + 1));
    if (number == 0) return;
    AddChange("constant", SpanOf(token), token.text, absl::StrCat(number - 1));
  }

  // The token's neighbours in each set that has it.
  void AddMember(const TlaToken &token) {
    std::string_view text = Text(SpanOf(token));
    for (const std::vector<std::string> &set : sets_) {
      auto member = absl::c_find(set, text);
      if (member == set.end()) continue;
      auto next =
          std::next(member) == set.end() ? set.begin() : std::next(member);
      auto previous = std::prev(member == set.begin() ? set.end() : member);
      AddChange("constant", SpanOf(token), text, *previous);
      if (next != previous) AddChange("constant", SpanOf(token), text, *next);
    }
  }

  // The elements of the tuple at `at`, but not of what UNCHANGED or `_` of a
  // fairness has: those are variables.
  void AddTuple(size_t at) {
    std::string_view before = at > 0 ? tokens_[at - 1].text : "";
    if (before == "UNCHANGED" || before == "_" || definition_.name == "vars") {
      return;
    }
    std::vector<TlaSpan> elements = Elements(at);
    if (elements.size() < 2) return;
    // An element goes with the comma after it, the last with the one before.
    for (size_t i = 0; i + 1 < elements.size(); ++i) {
      Add("drop-step", "drop-step",
          {.start = elements[i].start, .end = elements[i + 1].start}, "");
    }
    Add("drop-step", "drop-step",
        {.start = elements[elements.size() - 2].end,
         .end = elements.back().end},
        "");
    for (size_t i = 0; i + 1 < elements.size(); ++i) {
      TlaSpan one = elements[i];
      TlaSpan other = elements[i + 1];
      Add("swap-step", "swap-step", {.start = one.start, .end = other.end},
          absl::StrCat(Text(other),
                       Text({.start = one.end, .end = other.start}),
                       Text(one)));
    }
  }

  // The step that the label names is skipped, for the one after it.
  void AddSkippedStep(const TlaToken &label) {
    std::string_view name = Text(SpanOf(label));
    auto next = successors_.find(name);
    if (next == successors_.end()) return;
    AddChange("drop-step", SpanOf(label), name, next->second);
  }

  const TlaModule &module_;
  const TlaDefinition &definition_;
  const absl::btree_set<std::string> &effectful_;
  std::span<const std::vector<std::string>> sets_;
  const Labels &successors_;
  std::span<const TlaToken> tokens_;
  std::vector<Mutant> mutants_;
};

bool IsWanted(const TlaMutationInput &input, const TlaModule &module,
              const TlaDefinition &definition) {
  if (definition.body >= definition.end ||
      absl::c_contains(input.views, definition.name) ||
      (input.arid != nullptr && input.arid->IsArid(definition.name))) {
    return false;
  }
  if (!input.changed.has_value()) return true;
  int first = module.tokens()[definition.start].line;
  int last = module.tokens()[definition.end - 1].line;
  return absl::c_any_of(*input.changed, [&](const LineRange &range) {
    return range.first <= last && range.last >= first;
  });
}

bool IsArid(const TlaModule &module, const absl::btree_set<int> &arid,
            const Mutant &mutant) {
  int last = module.LineOf(mutant.end - 1);
  for (int line = module.LineOf(mutant.start); line <= last; ++line) {
    if (arid.contains(line)) return true;
  }
  return false;
}

}  // namespace

absl::StatusOr<std::vector<Mutant>> TlaMutants(const TlaMutationInput &input) {
  ASSIGN_OR_RETURN(absl::btree_set<int> arid, AridTlaLines(input.source));
  TlaModule module(input.source);
  absl::btree_set<std::string> effectful =
      EffectfulDefinitions(module, input.extended);
  Labels successors = PcSuccessors(module);
  auto change = [](const Mutant &mutant) {
    return std::tie(mutant.start, mutant.end, mutant.replacement);
  };
  std::vector<Mutant> mutants;
  absl::btree_map<std::string, int> with_key;
  for (const TlaDefinition &definition : module.definitions()) {
    if (!IsWanted(input, module, definition)) continue;
    std::vector<Mutant> found =
        DefinitionMutants(module, definition, effectful, input.sets, successors)
            .Find();
    absl::c_stable_sort(found, [&](const Mutant &a, const Mutant &b) {
      return change(a) < change(b);
    });
    auto repeated = std::ranges::unique(found, {}, change);
    found.erase(repeated.begin(), repeated.end());
    for (Mutant &mutant : found) {
      if (IsArid(module, arid, mutant)) continue;
      mutant.file = input.file;
      mutant.function = definition.name;
      mutant.line = module.LineOf(mutant.start);
      mutant.key = MutantKey(mutant);
      mutant.nth = ++with_key[mutant.key];
      mutants.push_back(std::move(mutant));
    }
  }
  return mutants;
}

}  // namespace dcfs
