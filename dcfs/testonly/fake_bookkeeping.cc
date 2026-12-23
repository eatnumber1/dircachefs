// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/fake_bookkeeping.h"

#include <cstdint>
#include <optional>

#include "dcfs/protocol_events.h"

namespace dcfs {

// Out of line, so that the vtable is emitted here alone (-Wweak-vtables).
std::optional<uint64_t> FakeBookkeeping::Lookups(Ino id) const {
  auto it = lookups.find(id);
  if (it == lookups.end()) return std::nullopt;
  return it->second;
}

}  // namespace dcfs
