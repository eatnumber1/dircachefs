// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// absl::StrFormat for the proofs: every text is empty, as nothing decides by
// what an error says. crux ends on no proof that formats a number of 64 bits.
#include <cstddef>
#include <string>

#include "absl/base/nullability.h"

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the name, as the
// symbol it overrides. The format and the arguments are each a pointer and a
// length.
std::string
NoText(const void *absl_nullable, size_t, const void *absl_nullable, size_t) __asm__(
    "_ZN4absl12lts_2026081719str_format_"
    "internal10FormatPackENS1_21UntypedFormatSpecImplENS0_"
    "4SpanIKNS1_13FormatArgImplEEE");
// NOLINTNEXTLINE(modernize-use-string-view): the type that its symbol returns
std::string NoText(const void *absl_nullable, size_t, const void *absl_nullable,
                   size_t) {
  return "";
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
