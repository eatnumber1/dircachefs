// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/interruption_point.h"

#include <cerrno>

#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "dcfs/context.h"
#include "dcfs/protocol_events.h"

namespace dcfs {

absl::Status CheckInterrupted(Context &ctx, const Request &request,
                              InterruptionPoint point) {
  if (!request.interrupts->Interrupted()) return absl::OkStatus();
  // Model: Interrupt.
  ctx.events->Interrupted(ctx);
  return ErrnoToStatus(EINTR, absl::StrCat("Interrupted before ", point));
}

}  // namespace dcfs
