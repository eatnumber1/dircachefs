// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the harnesses of the command line's readers share: words of any bytes,
// and a case to each path.
#ifndef TOOLS_PARSER_PROOF_WORDS_HARNESS_H_
#define TOOLS_PARSER_PROOF_WORDS_HARNESS_H_

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "bedrock/proof/crucible.h"
#include "tools/parser_proof/text_harness.h"

namespace dcfs {

// Any answer. Each case is a path of its own, which ends with it: crux keeps
// the paths apart, so that it knows on each what the answer holds.
inline bool Either() { return (CrucibleInt8("either") & 1) != 0; }

// A word: `start`, and then `any` bytes that may be any.
struct Word {
  std::string_view start;
  size_t any;

  // NOLINTNEXTLINE(google-explicit-constructor): a table of them reads better
  constexpr Word(std::string_view its_start, size_t its_any = 0)
      : start(its_start), any(its_any) {}

  std::string Text() const {
    std::string text(start);
    for (size_t i = 0; i < any; ++i) {
      text.push_back(static_cast<char>(CrucibleInt8("byte")));
    }
    return text;
  }
};

// The two lists have the same texts in the same order.
inline void CheckTexts(const std::vector<std::string> &told,
                       const std::vector<std::string> &expected,
                       std::string_view what) {
  CheckText(told.size() == expected.size(), what);
  if (told.size() != expected.size()) return;
  for (size_t i = 0; i < told.size(); ++i) {
    CheckText(SameText(told[i], expected[i]), what);
  }
}

// Calls `prove` with the words of each of `cases` that is of the part `part` of
// `parts`, each in a path of its own.
template <typename Cases, typename Prove>
void ForEachWords(const Cases &cases, size_t part, size_t parts, Prove prove) {
  size_t next = 0;
  for (const auto &words : cases) {
    if (next++ % parts != part || !Either()) continue;
    std::vector<std::string> texts;
    texts.reserve(words.size());
    for (const Word &word : words) texts.push_back(word.Text());
    prove(texts);
    return;
  }
}

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_WORDS_HARNESS_H_
