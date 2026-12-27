// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The decimal digits of a number, as Abseil writes them, for the proofs of code
// that compares a number with a text. (stubs.cc has one digit, always 0, for
// the texts that nothing reads.) Linked last, over that one (bitcode.bzl).

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "absl/base/nullability.h"
#include "bedrock/span_of.h"

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves this name, as
// the symbol it overrides (its `__asm__`).

// The digits of `value` and a zero byte, whose address it returns.
void *absl_nonnull DigitsOf(uint64_t value, void *absl_nonnull buffer) __asm__(
    "_ZN4absl12lts_2026081716numbers_internal15FastIntToBufferEmPc");
void *absl_nonnull DigitsOf(uint64_t value, void *absl_nonnull buffer) {
  constexpr size_t kMostDigits = 20;
  constexpr uint64_t kTen = 10;
  std::array<char, kMostDigits> digits = {};
  size_t count = 0;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  do {
    digits[count++] = static_cast<char>('0' + (value % kTen));
    value /= kTen;
  } while (value > 0);
  std::span<char> out =
      SpanOf(static_cast<char *absl_nonnull>(buffer), count + 1);
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < count; ++i) out[i] = digits[count - 1 - i];
  out[count] = '\0';
  return &out[count];
}

// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
