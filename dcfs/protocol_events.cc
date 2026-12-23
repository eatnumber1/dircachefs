// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/protocol_events.h"

namespace dcfs {

// Out of line, so that each vtable is emitted here alone (-Wweak-vtables).
Bookkeeping::~Bookkeeping() = default;
ProtocolEvents::~ProtocolEvents() = default;

}  // namespace dcfs
