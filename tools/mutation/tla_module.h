// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A TLA+ module as tokens and definitions, for the mutation operators. This is
// no parser: a definition is a name at column 0 with `==` after it and its
// parameters.
#ifndef DCFS_TOOLS_MUTATION_TLA_MODULE_H_
#define DCFS_TOOLS_MUTATION_TLA_MODULE_H_

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"

namespace dcfs {

// The source with its comments blank and the characters of its strings `_`.
// Each offset and each line stays.
std::string MaskTla(std::string_view source);

struct TlaToken {
  std::string_view text;  // of the masked source
  size_t start = 0;
  size_t end = 0;
  int line = 0;  // from 1
  size_t column = 0;
  bool first = false;  // on its line
  // How many brackets are open around it. A bracket is not in itself.
  int depth = 0;
};

bool OpensBracket(const TlaToken &token);
bool ClosesBracket(const TlaToken &token);

// The token that closes the bracket at `open`, or `end` if none before it does.
size_t ClosingBracket(std::span<const TlaToken> tokens, size_t open,
                      size_t end);

// The tokens [start, end) of a definition; those of its body are [body, end).
struct TlaDefinition {
  std::string_view name;
  size_t start = 0;
  size_t end = 0;
  size_t body = 0;
};

class TlaModule {
 public:
  // The source must outlive the module.
  explicit TlaModule(std::string_view source);
  TlaModule(const TlaModule &) = delete;
  TlaModule &operator=(const TlaModule &) = delete;
  TlaModule(TlaModule &&) = delete;
  TlaModule &operator=(TlaModule &&) = delete;
  ~TlaModule() = default;

  std::string_view source() const { return source_; }
  std::string_view masked() const { return masked_; }
  const std::vector<TlaToken> &tokens() const { return tokens_; }
  const std::vector<TlaDefinition> &definitions() const { return definitions_; }

  int LineOf(size_t offset) const;

 private:
  void Tokenize();
  void FindDefinitions();

  std::string_view source_;
  std::string masked_;
  std::vector<size_t> line_starts_;
  std::vector<TlaToken> tokens_;
  std::vector<TlaDefinition> definitions_;
};

// The names in a masked text.
absl::btree_set<std::string_view> TlaWords(std::string_view masked);

// The definitions that change the state: those with a prime or UNCHANGED, and
// those that use one of them. `extended` has the sources of the modules that
// `module` extends.
absl::btree_set<std::string> EffectfulDefinitions(
    const TlaModule &module, std::span<const std::string> extended);

// The modules that a module's EXTENDS names.
std::vector<std::string> ExtendedModules(std::string_view source);

// The definitions that a configuration names as TLC's VIEW.
std::vector<std::string> ViewNames(std::string_view config);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_TLA_MODULE_H_
