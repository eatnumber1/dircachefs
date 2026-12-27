// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The code of an errno (errno_code.h), over Abseil's own function.
#include "absl/status/status.h"
#include "tools/parser_proof/errno_code.h"

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the name, as the
// symbol it overrides (the `__asm__`).
absl::StatusCode CodeOfErrno(int error) __asm__(
    "_ZN4absl12lts_2026081717ErrnoToStatusCodeEi");
absl::StatusCode CodeOfErrno(int error) { return ErrnoCode(error); }
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
