// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// absl::SimpleAtoi in the proof of dcfs/nfs4_acl.cc over any bytes
// (harness_acl_bytes.cc): crux takes too long over the value of a number of
// many digits, by which no byte is chosen. It reads each character of the text,
// as the original may, and none beside it, says that the number fits or not as
// the harness says, and gives any number: more than the original does.
#include <cstdint>
#include <string_view>

#include "absl/base/nullability.h"
#include "tools/parser_proof/acl_common.h"
#include "tools/parser_proof/acl_number.h"

namespace dcfs {

NumberGhost g_number;

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves this name, as the
// symbol it overrides (the `__asm__`).
bool ReadNumber(std::string_view text, uint32_t *absl_nonnull value, int base) __asm__(
    "_ZN4absl12lts_2026081716numbers_internal18safe_strtou32_baseENSt3__117"
    "basic_string_viewIcNS2_11char_traitsIcEEEEPji");
bool ReadNumber(std::string_view text, uint32_t *absl_nonnull value,
                int /*base*/) {
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (char c : text) g_number.read |= static_cast<unsigned char>(c);
  *value = Any32("number");
  if (text.empty()) return false;  // as the original
  Check(g_number.asked < g_number.numbers, "asked-of-no-number");
  return g_number.fits[g_number.asked++];
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
