// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TOOLS_PARSER_PROOF_CLEARED_H_
#define TOOLS_PARSER_PROOF_CLEARED_H_

// For the storage that a harness constructs dcfs's Context in.

#include <algorithm>
#include <cstdint>

#include "absl/base/nullability.h"
#include "bedrock/span_of.h"

namespace dcfs {

// Where `value` is, its bytes zero, before a constructor writes some of them.
// Clang reads what an empty std::optional would hold before it looks whether
// it holds a value, and then drops what it read. crux-llvm refuses to read a
// byte that nothing wrote, and a bool that is neither 0 nor 1, so the bytes
// can't be any.
template <typename T>
T *absl_nonnull Cleared(T &value) {
  std::ranges::fill(
      // NOLINTNEXTLINE(bugprone-casting-through-void): any T's bytes.
      SpanOf(static_cast<uint8_t *>(static_cast<void *>(&value)), sizeof(T)),
      uint8_t{0});
  return &value;
}

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_CLEARED_H_
