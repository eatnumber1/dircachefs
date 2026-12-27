// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The texts that dcfs/mount_dcfs.cc joins and that a proof of it reads: that of
// EncodeStartupWarning, and the label that UnhonoredNativeOptions names. In the
// other proofs nothing reads what absl::StrCat makes, and stubs.cc has empty
// texts for it. These do as the real functions do.
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string>

#include "absl/base/nullability.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"

namespace dcfs {
namespace {

std::string Join(
    std::initializer_list<const absl::AlphaNum *absl_nonnull> pieces) {
  std::string joined;
  for (const absl::AlphaNum *piece : pieces) joined += piece->Piece();
  return joined;
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, as
// the symbols they override (the `__asm__` of each).

// absl::StrCat of two pieces.
std::string JoinTwo(const absl::AlphaNum &, const absl::AlphaNum &) __asm__(
    "_ZN4absl12lts_202608176StrCatERKNS0_8AlphaNumES3_");
std::string JoinTwo(const absl::AlphaNum &a, const absl::AlphaNum &b) {
  return Join({&a, &b});
}

// absl::StrCat of four pieces.
std::string JoinFour(
    const absl::AlphaNum &, const absl::AlphaNum &, const absl::AlphaNum &,
    const absl::AlphaNum
        &) __asm__("_ZN4absl12lts_202608176StrCatERKNS0_8AlphaNumES3_S3_S3_");
std::string JoinFour(const absl::AlphaNum &a, const absl::AlphaNum &b,
                     const absl::AlphaNum &c, const absl::AlphaNum &d) {
  return Join({&a, &b, &c, &d});
}

// The digits of `value` and a zero byte, whose address it returns.
void *absl_nonnull DigitsOf(uint64_t value, void *absl_nonnull buffer) __asm__(
    "_ZN4absl12lts_2026081716numbers_internal15FastIntToBufferEmPc");
void *absl_nonnull DigitsOf(uint64_t value, void *absl_nonnull buffer) {
  constexpr size_t kMostDigits = 20;
  constexpr uint64_t kTen = 10;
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
