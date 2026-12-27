// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/tla_module.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_split.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

void Fill(size_t start, size_t end, char with, std::string &text) {
  for (size_t i = start; i < std::min(end, text.size()); ++i) {
    if (text[i] != '\n') text[i] = with;
  }
}

// Where the comment whose `(*` is at `start` ends. Such comments nest.
size_t BlockCommentEnd(std::string_view source, size_t start) {
  int depth = 0;
  size_t at = start;
  while (at < source.size()) {
    std::string_view rest = source.substr(at);
    if (rest.starts_with("(*")) {
      ++depth;
      at += 2;
    } else if (rest.starts_with("*)")) {
      --depth;
      at += 2;
      if (depth == 0) return at;
    } else {
      ++at;
    }
  }
  return source.size();
}

// Where the quote that ends the string at `start` is, or the end of its line.
size_t StringEnd(std::string_view source, size_t start) {
  size_t at = start + 1;
  while (at < source.size() && source[at] != '"' && source[at] != '\n') {
    at += source[at] == '\\' ? 2 : 1;
  }
  return std::min(at, source.size());
}

bool IsKeyword(std::string_view word) {
  static const absl::NoDestructor<absl::btree_set<std::string_view>> kKeywords(
      {"EXTENDS", "CONSTANT", "CONSTANTS", "VARIABLE", "VARIABLES", "ASSUME",
       "ASSUMPTION", "THEOREM", "INSTANCE", "MODULE", "RECURSIVE", "USE",
       "PROOF", "LOCAL", "LEMMA", "PROPOSITION", "COROLLARY", "AXIOM"});
  return kKeywords->contains(word);
}

bool StartsName(std::string_view token) {
  return token.front() == '_' ||
         absl::ascii_isalpha(static_cast<unsigned char>(token.front()));
}

// The token after the parameters of a definition, if `at` is their bracket.
size_t AfterParameters(std::span<const TlaToken> tokens, size_t at,
                       size_t end) {
  if (at >= end || (tokens[at].text != "(" && tokens[at].text != "[")) {
    return at;
  }
  return ClosingBracket(tokens, at, end) + 1;
}

// The definition in the tokens [start, end), whose first is at column 0.
std::optional<TlaDefinition> DefinitionIn(std::span<const TlaToken> tokens,
                                          size_t start, size_t end) {
  size_t at = tokens[start].text == "LOCAL" ? start + 1 : start;
  if (at >= end || IsKeyword(tokens[at].text) || !StartsName(tokens[at].text)) {
    return std::nullopt;
  }
  std::string_view name = tokens[at].text;
  at = AfterParameters(tokens, at + 1, end);
  if (at >= end || tokens[at].text != "==") return std::nullopt;
  return TlaDefinition{
      .name = name, .start = start, .end = end, .body = at + 1};
}

bool HasEffect(std::string_view masked) {
  return absl::StrContains(masked, '\'') ||
         absl::StrContains(masked, "UNCHANGED");
}

void AddBodies(const TlaModule &module,
               absl::btree_map<std::string, std::string_view> &bodies) {
  for (const TlaDefinition &definition : module.definitions()) {
    std::string_view body;
    if (definition.body < definition.end) {
      size_t start = module.tokens()[definition.body].start;
      size_t end = module.tokens()[definition.end - 1].end;
      body = module.masked().substr(start, end - start);
    }
    bodies.insert_or_assign(definition.name, body);
  }
}

}  // namespace

std::string MaskTla(std::string_view source) {
  std::string masked(source);
  size_t at = 0;
  while (at < source.size()) {
    std::string_view rest = source.substr(at);
    size_t end = at + 1;
    if (rest.starts_with("(*")) {
      end = BlockCommentEnd(source, at);
      Fill(at, end, ' ', masked);
    } else if (rest.starts_with("\\*")) {
      end = std::min(source.find('\n', at), source.size());
      Fill(at, end, ' ', masked);
    } else if (rest.front() == '"') {
      size_t quote = StringEnd(source, at);
      Fill(at + 1, quote, '_', masked);
      end = quote + 1;
    }
    at = end;
  }
  return masked;
}

bool OpensBracket(const TlaToken &token) {
  return token.text == "(" || token.text == "[" || token.text == "{" ||
         token.text == "<<";
}

bool ClosesBracket(const TlaToken &token) {
  return token.text == ")" || token.text == "]" || token.text == "}" ||
         token.text == ">>";
}

size_t ClosingBracket(std::span<const TlaToken> tokens, size_t open,
                      size_t end) {
  for (size_t i = open + 1; i < end; ++i) {
    if (ClosesBracket(tokens[i]) && tokens[i].depth == tokens[open].depth) {
      return i;
    }
  }
  return end;
}

TlaModule::TlaModule(std::string_view source)
    : source_(source), masked_(MaskTla(source)) {
  line_starts_.push_back(0);
  for (size_t i = 0; i < source.size(); ++i) {
    if (source[i] == '\n') line_starts_.push_back(i + 1);
  }
  Tokenize();
  FindDefinitions();
}

int TlaModule::LineOf(size_t offset) const {
  return static_cast<int>(absl::c_upper_bound(line_starts_, offset) -
                          line_starts_.begin());
}

void TlaModule::Tokenize() {
  static const absl::NoDestructor<RE2> kToken(
      R"re(("[^"\n]*"|-{4,}|={4,}|/\\|\\/|\\[A-Za-z]+|<=>|=>|==|\|->|->|<-|<<)re"
      R"re(|>>|<=|>=|=<|/=|\.\.\.?|::|:>|@@|~>|\[\]|<>)re"
      R"re(|[A-Za-z_][A-Za-z0-9_]*|\d+|\S))re",
      RE2::Latin1);
  std::string_view rest = masked_;
  std::string_view text;
  int depth = 0;
  while (RE2::FindAndConsume(&rest, *kToken, &text)) {
    size_t end = masked_.size() - rest.size();
    TlaToken token = {.text = text, .start = end - text.size(), .end = end};
    token.line = LineOf(token.start);
    token.column =
        token.start - line_starts_[static_cast<size_t>(token.line) - 1];
    token.first = tokens_.empty() || tokens_.back().line != token.line;
    if (ClosesBracket(token)) --depth;
    token.depth = depth;
    if (OpensBracket(token)) ++depth;
    tokens_.push_back(token);
  }
}

void TlaModule::FindDefinitions() {
  std::vector<size_t> heads;
  for (size_t i = 0; i < tokens_.size(); ++i) {
    if (tokens_[i].column == 0) heads.push_back(i);
  }
  heads.push_back(tokens_.size());
  for (size_t i = 0; i + 1 < heads.size(); ++i) {
    std::optional<TlaDefinition> definition =
        DefinitionIn(tokens_, heads[i], heads[i + 1]);
    if (definition.has_value()) definitions_.push_back(*definition);
  }
}

absl::btree_set<std::string_view> TlaWords(std::string_view masked) {
  static const absl::NoDestructor<RE2> kWord("([A-Za-z_][A-Za-z0-9_]*)",
                                             RE2::Latin1);
  absl::btree_set<std::string_view> words;
  std::string_view word;
  while (RE2::FindAndConsume(&masked, *kWord, &word)) words.insert(word);
  return words;
}

absl::btree_set<std::string> EffectfulDefinitions(
    const TlaModule &module, std::span<const std::string> extended) {
  std::vector<std::unique_ptr<TlaModule>> others;
  others.reserve(extended.size());
  absl::btree_map<std::string, std::string_view> bodies;
  AddBodies(module, bodies);
  for (const std::string &source : extended) {
    others.push_back(std::make_unique<TlaModule>(source));
    AddBodies(*others.back(), bodies);
  }
  absl::btree_set<std::string> effectful;
  absl::btree_map<std::string, absl::btree_set<std::string_view>> uses;
  for (const auto &[name, body] : bodies) {
    if (HasEffect(body)) {
      effectful.insert(name);
    } else {
      uses.emplace(name, TlaWords(body));
    }
  }
  auto becomes_effectful = [&effectful](const auto &definition) {
    if (absl::c_none_of(definition.second, [&](std::string_view word) {
          return effectful.contains(word);
        })) {
      return false;
    }
    effectful.insert(definition.first);
    return true;
  };
  while (absl::erase_if(uses, becomes_effectful) > 0) {
  }
  return effectful;
}

std::vector<std::string> ExtendedModules(std::string_view source) {
  static const absl::NoDestructor<RE2> kExtends(
      R"(\bEXTENDS\b([^=]*?)(?:\n\s*\n|\n[A-Z]+\b))", RE2::Latin1);
  static const absl::NoDestructor<RE2> kName(R"(([A-Za-z_]\w*))", RE2::Latin1);
  std::string masked = MaskTla(source);
  std::string_view names;
  std::vector<std::string> modules;
  if (!RE2::PartialMatch(masked, *kExtends, &names)) return modules;
  std::string name;
  while (RE2::FindAndConsume(&names, *kName, &name)) modules.push_back(name);
  return modules;
}

std::vector<std::string> ViewNames(std::string_view config) {
  static const absl::NoDestructor<RE2> kView(R"(\s*VIEW\s+(\w+)\s*)");
  std::vector<std::string> names;
  std::string name;
  for (std::string_view line : absl::StrSplit(config, '\n')) {
    if (RE2::FullMatch(line, *kView, &name)) names.push_back(name);
  }
  return names;
}

}  // namespace dcfs
