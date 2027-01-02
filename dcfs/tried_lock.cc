// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/tried_lock.h"

namespace dcfs {
namespace {

template <typename Lock>
concept MayBeWaitedFor = requires(Lock &lock) { lock.lock(); } ||
                         requires(Lock &lock) { lock.Lock(); };
static_assert(!MayBeWaitedFor<TriedLock>, "its holder may wait for a disk");

}  // namespace

bool TriedLock::TryLock() { return try_lock(); }

void TriedLock::Unlock() { unlock(); }

}  // namespace dcfs
