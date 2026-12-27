// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a function of dcfs needs of the language to run in crux, and no result
// depends on.
#include <cstdint>

#include "absl/base/nullability.h"

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

// A static of a function, made once: there is one thread.
int GuardAcquire(const uint8_t *absl_nonnull guard) __asm__(
    "__cxa_guard_acquire");
int GuardAcquire(const uint8_t *absl_nonnull guard) {
  return *guard == 0 ? 1 : 0;
}
void GuardRelease(uint8_t *absl_nonnull guard) __asm__("__cxa_guard_release");
void GuardRelease(uint8_t *absl_nonnull guard) { *guard = 1; }
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
