// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// `operator new` whose memory holds any bytes. That of crux holds none until
// they are written, and a read of it is an error. A vector of strings that
// grows moves each string whole, and a short one is not written past its end.
//
// What a proof with this no longer shows is that no byte is read before it is
// written. But what is proved is proved for every value such a byte can have.
#include <cstddef>
#include <cstdint>
#include <cstdlib>

#include "absl/base/nullability.h"
#include "bedrock/proof/crucible.h"

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the name, as the
// symbol it overrides (`__asm__`).
void *absl_nonnull AnyHeap(size_t size) __asm__("_Znwm");
void *absl_nonnull AnyHeap(size_t size) {
  void *memory = std::malloc(size);
  CrucibleAssume(static_cast<uint8_t>(memory != nullptr), __FILE__, __LINE__);
  CrucibleHavocMemory(memory, size);
  return memory;
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
