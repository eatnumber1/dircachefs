// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/kernel_cache.h"

namespace dcfs {

// Out of line, so that the vtable is emitted here alone (-Wweak-vtables).
KernelCache::~KernelCache() = default;

}  // namespace dcfs
