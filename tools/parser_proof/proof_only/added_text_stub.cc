// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What dcfs adds to an error's text, for the proofs that ask for it
// (NoteAdded). In a file of its own: libc++'s own function is made in any that
// includes absl's status.
#include <cstddef>

#include "absl/base/nullability.h"
#include "tools/parser_proof/added_text.h"

namespace dcfs {

// The linker resolves this name, as the symbol it overrides.
// NOLINTBEGIN(misc-use-internal-linkage)
// What is written to the stream of an error's builder (bedrock's stubs.cc, 6).
using Text = signed char;
void *absl_nonnull
Added(void *absl_nonnull stream, const Text *absl_nonnull text, size_t) __asm__(
    "_ZNSt3__124__put_character_sequenceB9nqn230108IcNS_11char_traitsIcEEEERNS_"
    "13basic_ostreamIT_T0_EES7_PKS4_m");
void *absl_nonnull Added(void *absl_nonnull stream,
                         const Text *absl_nonnull text, size_t size) {
  if (size != 0) NoteAdded({reinterpret_cast<const char *>(text), size});
  return stream;
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
