// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The text that StartRun writes of how ids are mapped (dcfs/backing.cc,
// IdMapRecord). In the other proofs nothing reads what absl::StrCat makes, and
// stubs.cc has empty texts for it. Here the record is read, so these two do as
// the real functions do.
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "bedrock/span_of.h"

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, as
// the symbols they override (the `__asm__` of each).

// absl::StrCat of five pieces and more.
std::string JoinPieces(std::initializer_list<std::string_view>) __asm__(
    "_ZN4absl12lts_2026081716strings_internal9CatPiecesESt16initializer_"
    "listINSt3__117basic_string_viewIcNS3_11char_traitsIcEEEEE");
std::string JoinPieces(std::initializer_list<std::string_view> pieces) {
  std::string joined;
  for (std::string_view piece : pieces) joined += piece;
  return joined;
}

// The digits of `value` and a zero byte, whose address it returns.
void *absl_nonnull DigitsOf(uint32_t value, void *absl_nonnull buffer) __asm__(
    "_ZN4absl12lts_2026081716numbers_internal15FastIntToBufferEjPc");
void *absl_nonnull DigitsOf(uint32_t value, void *absl_nonnull buffer) {
  constexpr size_t kMostDigits = 10;
  constexpr uint32_t kTen = 10;
  std::array<char, kMostDigits> digits = {};
  size_t count = 0;
  do {
    digits[count++] = static_cast<char>('0' + (value % kTen));
    value /= kTen;
  } while (value > 0);
  std::span<char> out =
      SpanOf(static_cast<char *absl_nonnull>(buffer), count + 1);
  for (size_t i = 0; i < count; ++i) out[i] = digits[count - 1 - i];
  out[count] = '\0';
  return &out[count];
}

// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
