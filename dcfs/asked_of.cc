// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/asked_of.h"

#include <cstdint>

#include "absl/synchronization/mutex.h"
#include "dcfs/lifetime.h"

namespace dcfs {

bool AskedOf::FirstTime(Ino id, uint8_t asks) {
  auto &part = asked_.Of(static_cast<uint64_t>(id));
  absl::MutexLock lock(part.mutex);
  uint8_t &asked = part.value[id];
  bool first = (asked & asks) == 0;
  asked |= asks;
  return first;
}

void AskedOf::Forget(Ino id) {
  auto &part = asked_.Of(static_cast<uint64_t>(id));
  absl::MutexLock lock(part.mutex);
  part.value.erase(id);
}

}  // namespace dcfs
