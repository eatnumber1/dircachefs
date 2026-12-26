// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the harnesses of the readers of texts share: a text of a known length
// whose bytes may be any, and a check. A text is the whole of its buffer, so
// that a read before its first byte or past its last is an error of crux's.
#ifndef TOOLS_PARSER_PROOF_TEXT_HARNESS_H_
#define TOOLS_PARSER_PROOF_TEXT_HARNESS_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <utility>

#include "tools/parser_proof/crucible.h"

namespace dcfs {

// A condition the proof assumes.
inline void AssumeText(bool condition) {
  CrucibleAssume(static_cast<uint8_t>(condition), __FILE__, __LINE__);
}

// A condition the proof checks; crux names `what`, a literal, when it
// disproves it.
inline void CheckText(bool condition, std::string_view what) {
  CrucibleAssert(static_cast<uint8_t>(condition), what.data(), 0);
}

// Whether the two are the same bytes. (crux has no memcmp, which == calls.)
inline bool SameText(std::string_view one, std::string_view other) {
  if (one.size() != other.size()) return false;
  bool same = true;
  // As a plain loop: vectorized, it has values that crux does not take.
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < one.size(); ++i) same &= one[i] == other[i];
  return same;
}

// Any `kLength` bytes.
template <size_t kLength>
struct AnyText {
  std::array<char, kLength> bytes;
  AnyText() {
    if constexpr (kLength != 0) CrucibleHavocMemory(bytes.data(), kLength);
  }
  std::string_view view() const {
    return std::string_view(bytes.begin(), bytes.end());
  }
};

// Calls `prove` with a text of each length from kLeast to kMost.
template <size_t kLeast, size_t kMost, typename Prove>
void ForEachLength(Prove prove) {
  [&]<size_t... kMore>(std::index_sequence<kMore...>) {
    (prove(AnyText<kLeast + kMore>().view()), ...);
  }(std::make_index_sequence<kMost - kLeast + 1>());
}

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_TEXT_HARNESS_H_
