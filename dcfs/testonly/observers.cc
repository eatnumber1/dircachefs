// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/observers.h"

#include <string_view>

#include "absl/types/source_location.h"
#include "dcfs/context.h"
#include "dcfs/protocol_events.h"
#include "dcfs/sqlite.h"

namespace dcfs {

// Out of line, so that the vtable is emitted here alone (-Wweak-vtables).
void Observers::RequestBegin(Context &ctx, const ProtocolRequest &request) {
  for (ProtocolEvents *o : observers_) o->RequestBegin(ctx, request);
}

void Observers::BackingCall(Context &ctx, std::string_view what,
                            absl::SourceLocation site) {
  for (ProtocolEvents *o : observers_) o->BackingCall(ctx, what, site);
  // What they read must not hold the lock during the call.
  ctx.db.EndReads();
}

}  // namespace dcfs
