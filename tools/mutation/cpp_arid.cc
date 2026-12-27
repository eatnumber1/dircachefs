// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/cpp_arid.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "re2/re2.h"
#include "tools/mutation/cpp_ast.h"
#include "tools/mutation/cpp_operators.h"

namespace dcfs {
namespace {

// Where the literal, whose quote is at `start`, ends.
size_t LiteralEnd(std::string_view source, size_t start) {
  size_t at = start + 1;
  while (at < source.size() && source[at] != source[start]) {
    at += source[at] == '\\' ? 2 : 1;
  }
  return std::min(at + 1, source.size());
}

// Where the comment or the literal at `start` ends, or `start` if there is
// none.
size_t BlankEnd(std::string_view source, size_t start) {
  std::string_view rest = source.substr(start);
  if (rest.front() == '"' || rest.front() == '\'') {
    return LiteralEnd(source, start);
  }
  if (rest.starts_with("//")) {
    return std::min(source.find('\n', start), source.size());
  }
  if (rest.starts_with("/*")) {
    size_t end = source.find("*/", start);
    return end == std::string_view::npos ? source.size() : end + 2;
  }
  return start;
}

bool Opens(char c) { return c == '(' || c == '[' || c == '{'; }
bool Closes(char c) { return c == ')' || c == ']' || c == '}'; }

// After the bracket that closes the one at `open`, or nothing.
std::optional<size_t> AfterClosing(std::string_view masked, size_t open) {
  int depth = 0;
  for (size_t i = open; i < masked.size(); ++i) {
    if (Opens(masked[i])) ++depth;
    if (Closes(masked[i]) && --depth == 0) return i + 1;
  }
  return std::nullopt;
}

// Where the `;` is that ends the statement from `start`, or the bracket that
// closes the block around it.
size_t StatementEnd(std::string_view masked, size_t start) {
  int depth = 0;
  for (size_t i = start; i < masked.size(); ++i) {
    if (Opens(masked[i])) ++depth;
    if (Closes(masked[i]) && --depth < 0) return i;
    if (masked[i] == ';' && depth == 0) return i;
  }
  return masked.size();
}

// Whether the name at `at` is part of a longer one or of a directive.
bool IsNoUse(std::string_view masked, size_t at) {
  if (at == 0) return false;
  char before = masked[at - 1];
  if (absl::ascii_isalnum(static_cast<unsigned char>(before)) ||
      before == '_' || before == '.' || before == ':') {
    return true;
  }
  size_t line = masked.rfind('\n', at - 1);
  line = line == std::string_view::npos ? 0 : line + 1;
  return absl::StripLeadingAsciiWhitespace(masked.substr(line, at - line))
      .starts_with('#');
}

// A use `NAME(...)` of a macro.
struct MacroUse {
  std::string_view name;
  size_t start = 0;
  size_t open = 0;  // its parenthesis
};

// The uses in [start, end) of the macros that `names` matches.
std::vector<MacroUse> UsesOf(const RE2 &names, std::string_view masked,
                             size_t start, size_t end) {
  std::vector<MacroUse> uses;
  std::string_view rest = masked.substr(start, end - start);
  std::string_view use;
  std::string_view name;
  while (RE2::FindAndConsume(&rest, names, &use, &name)) {
    size_t after = end - rest.size();
    size_t at = after - use.size();
    if (IsNoUse(masked, at)) {
      rest = masked.substr(at + 1, end - at - 1);
      continue;
    }
    uses.push_back({.name = name, .start = at, .open = after - 1});
  }
  return uses;
}

}  // namespace

std::string MaskCpp(std::string_view source) {
  std::string masked(source);
  size_t at = 0;
  while (at < source.size()) {
    size_t end = BlankEnd(source, at);
    for (; at < end; ++at) {
      if (masked[at] != '\n') masked[at] = ' ';
    }
    if (at < source.size() && BlankEnd(source, at) == at) ++at;
  }
  return masked;
}

absl::Status CppAridRules::Add(std::string_view kind, std::string argument,
                               std::string reason) {
  if (kind == "macro") {
    macros_.insert_or_assign(std::move(argument), std::move(reason));
  } else if (kind == "macro-stream") {
    macro_streams_.insert_or_assign(std::move(argument), std::move(reason));
  } else if (kind == "function") {
    functions_.insert_or_assign(std::move(argument), std::move(reason));
  } else if (kind == "function-regex" || kind == "stream-head") {
    auto regex = std::make_unique<RE2>(argument, RE2::Quiet);
    if (!regex->ok()) {
      return InvalidArgumentErrorBuilder()
             << argument << ": " << regex->error();
    }
    (kind == "stream-head" ? stream_heads_ : function_patterns_)
        .push_back({.regex = std::move(regex), .reason = std::move(reason)});
  } else {
    return InvalidArgumentErrorBuilder() << "no rule is of the kind " << kind;
  }
  return absl::OkStatus();
}

absl::StatusOr<CppAridRules> CppAridRules::Parse(std::string_view text) {
  constexpr std::string_view kReason = " | ";
  CppAridRules rules;
  int number = 0;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    ++number;
    line = absl::StripAsciiWhitespace(line);
    if (line.empty() || line.starts_with('#')) continue;
    std::pair<std::string_view, std::string_view> parts =
        absl::StrSplit(line, absl::MaxSplits(kReason, 1));
    std::string_view reason = absl::StripAsciiWhitespace(parts.second);
    std::vector<std::string> words =
        absl::StrSplit(parts.first, ' ', absl::SkipEmpty());
    if (reason.empty() || words.size() < 2) {
      return InvalidArgumentErrorBuilder()
             << "arid.txt:" << number
             << ": want `KIND ARGUMENT... | reason`: " << line;
    }
    for (size_t i = 1; i < words.size(); ++i) {
      RETURN_IF_ERROR(rules.Add(words[0], words[i], std::string(reason)))
              .SetPrepend()
          << "arid.txt:" << number << ": ";
    }
  }
  return rules;
}

std::string_view CppAridRules::FunctionReason(std::string_view name) const {
  auto function = functions_.find(name);
  if (function != functions_.end()) return function->second;
  for (const Pattern &pattern : function_patterns_) {
    if (RE2::PartialMatch(name, *pattern.regex)) return pattern.reason;
  }
  return "";
}

// Why what is streamed into `call` is arid, if its first operand is a call
// whose name a rule matches. The span that is arid begins after that operand.
std::string_view CppAridRules::BuilderReason(AstRef call) const {
  std::string_view name = CalleeName(call);
  for (const Pattern &pattern : stream_heads_) {
    if (RE2::PartialMatch(name, *pattern.regex)) return pattern.reason;
  }
  return "";
}

void CppAridRules::AddStreamed(AstRef function, std::string_view masked,
                               std::vector<AridSpan> &spans) const {
  // The operands of an operator call are after its callee.
  constexpr size_t kBinaryParts = 3;
  for (AstRef node : function.Subtree()) {
    if (node->kind != AstKind::kOperatorCallExpr || !node->in_main_file ||
        !node->span.has_value() || !IsSpanOf(*node->span, masked)) {
      continue;
    }
    AstRef head = node;
    while (head->kind == AstKind::kOperatorCallExpr &&
           CalleeName(head) == "operator<<" &&
           head.Children().size() >= kBinaryParts) {
      head = Unwrapped(
          head.Children()[1],
          {AstKind::kImplicitCastExpr, AstKind::kExprWithCleanups,
           AstKind::kBindTemporaryExpr, AstKind::kMaterializeTemporaryExpr});
    }
    if (!IsCall(head->kind) || !head->span.has_value()) continue;
    std::string_view reason = BuilderReason(head);
    if (reason.empty()) continue;
    spans.push_back(
        {.start = head->span->end, .end = node->span->end, .reason = reason});
  }
}

std::vector<AridSpan> CppAridRules::SpansIn(AstRef function,
                                            std::string_view masked) const {
  size_t start = 0;
  size_t end = masked.size();
  if (function->span.has_value()) {
    start = std::min(function->span->start, end);
    end = std::min(function->span->end, end);
  }
  std::vector<AridSpan> spans;
  for (const Names *absl_nonnull names : {&macros_, &macro_streams_}) {
    if (names->empty()) continue;
    std::string any = absl::StrJoin(
        *names, "|", [](std::string *absl_nonnull out, const auto &macro) {
          absl::StrAppend(out, RE2::QuoteMeta(macro.first));
        });
    RE2 regex(absl::StrCat("((", any, R"()\s*\())"), RE2::Latin1);
    for (const MacroUse &use : UsesOf(regex, masked, start, end)) {
      std::optional<size_t> after = AfterClosing(masked, use.open);
      if (!after.has_value()) continue;
      spans.push_back({.start = names == &macros_ ? use.start : *after,
                       .end = StatementEnd(masked, *after),
                       .reason = names->find(use.name)->second});
    }
  }
  AddStreamed(function, masked, spans);
  return spans;
}

}  // namespace dcfs
