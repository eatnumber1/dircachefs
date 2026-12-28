// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/inline_io.h"

#include <optional>

#include "ringwork/inbox.h"
#include "ringwork/io.h"

namespace dcfs {

std::optional<int> InlineIo::Submit(co::Operation &operation) {
  return operation.Call();
}

void InlineIo::Cancel(co::Operation & /*operation*/) {}

co::Inbox &InlineIo::inbox() { return inbox_.emplace(nullptr); }

}  // namespace dcfs
