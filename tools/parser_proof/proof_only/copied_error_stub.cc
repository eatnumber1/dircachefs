// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The copy of an absl::StatusBuilder, which bedrock's ASSIGN_OR_RETURN makes of
// the one that it has added its text to: of the error alone. The real one
// copies what is only set for a builder that logs, too, which crux does not
// read before it is set. No text is kept in any proof, so none is lost here;
// but a builder that logs would not, and no proof would say so: link this only
// where none does.
#include "absl/base/nullability.h"

namespace dcfs {

// The linker resolves these names: the first two as the symbols they override
// (a constructor has two names), the third as absl's own.
// NOLINTBEGIN(misc-use-internal-linkage)
// (Its first member is the error.)
void CopyRep(void *absl_nonnull made, const void *absl_nonnull from) __asm__(
    "_ZN4absl12lts_2026081713StatusBuilder3RepC2ERKS2_");
void CopyWholeRep(
    void *absl_nonnull made,
    const void *absl_nonnull
        from) __asm__("_ZN4absl12lts_2026081713StatusBuilder3RepC1ERKS2_");
void MakeRep(void *absl_nonnull made, const void *absl_nonnull status) __asm__(
    "_ZN4absl12lts_2026081713StatusBuilder3RepC2ERKNS0_6StatusE");
void CopyRep(void *absl_nonnull made, const void *absl_nonnull from) {
  MakeRep(made, from);
}
void CopyWholeRep(void *absl_nonnull made, const void *absl_nonnull from) {
  MakeRep(made, from);
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
