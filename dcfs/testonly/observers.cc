// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/observers.h"

#include "dcfs/protocol_events.h"

namespace dcfs {

// Out of line, so that the vtable is emitted here alone (-Wweak-vtables).
void Observers::RequestBegin(Context &ctx, const ProtocolRequest &request) {
  for (ProtocolEvents *o : observers_) o->RequestBegin(ctx, request);
}

}  // namespace dcfs
