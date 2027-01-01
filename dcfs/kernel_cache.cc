// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Lent by fusewire: step 7 deletes this file. Build nothing new on it.
#include "dcfs/kernel_cache.h"

namespace dcfs {

// Out of line, so that the vtable is emitted here alone (-Wweak-vtables).
KernelCache::~KernelCache() = default;

}  // namespace dcfs
