// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// absl::SimpleAtoi in the proof of dcfs/nfs4_acl.cc over any bytes
// (harness_acl_bytes.cc): crux takes too long over the value of a number of
// many digits, by which no byte is chosen. It reads each character of the text,
// as the original may, and none beside it, and gives any number of the kind
// that the harness says: more than the original does.
#include <linux/posix_acl.h>

#include <cstdint>
#include <string_view>

#include "absl/base/nullability.h"
#include "tools/parser_proof/acl_common.h"
#include "tools/parser_proof/acl_number.h"

namespace dcfs {

NumberGhost g_number;

namespace {

// Any number but ACL_UNDEFINED_ID. As a sum of two halves crux sees without its
// solver that it is not that one: else whom an entry is about would depend on
// the number, and it would follow each entry both ways.
uint32_t AnyId() {
  static_assert(static_cast<uint32_t>(ACL_UNDEFINED_ID) == UINT32_MAX);
  return (Any32("number") >> 1U) + (Any32("number") >> 1U);
}

}  // namespace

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
  Number number = g_number.are[g_number.asked++];
  if (number == Number::kTooLarge) return false;
  *value = number == Number::kNoId ? static_cast<uint32_t>(ACL_UNDEFINED_ID)
                                   : AnyId();
  return true;
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
