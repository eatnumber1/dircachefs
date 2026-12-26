// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "fusewire/interrupts.h"

namespace dcfs {

// Out of line, so that the vtable is emitted here alone (-Wweak-vtables).
Interrupts::~Interrupts() = default;

}  // namespace dcfs
