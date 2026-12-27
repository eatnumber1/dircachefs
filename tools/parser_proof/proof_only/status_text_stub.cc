// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An error in words, for a line of the log or for another error's text, over
// @bedrock//bedrock/proof:errno_stubs, which refuses to give one: any text of
// one byte. What dcfs decided by what it says would so be seen to go either
// way, but not what it decided by its length.
#include <cstdint>
#include <string>

#include "absl/status/status.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {

// The linker resolves this name, as the symbol it overrides (the `__asm__`),
// and it returns the type that the symbol returns.
// NOLINTBEGIN(misc-use-internal-linkage,modernize-use-string-view)
std::string StatusText(uintptr_t rep, absl::StatusToStringMode mode) __asm__(
    "_ZN4absl12lts_202608176Status12ToStringSlowEmNS0_18StatusToStringModeE");
std::string StatusText(uintptr_t, absl::StatusToStringMode) {
  return {static_cast<char>(Any32("status-text"))};
}
// NOLINTEND(misc-use-internal-linkage,modernize-use-string-view)

}  // namespace dcfs
