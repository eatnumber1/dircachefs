// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TRIED_LOCK_H_
#define DCFS_TRIED_LOCK_H_

#include "absl/base/attributes.h"
#include "absl/base/thread_annotations.h"
#include "absl/synchronization/mutex.h"

namespace dcfs {

// A lock that nobody waits for: it is only ever tried. So, unlike a mutex
// (dcfs/mutex_users.txt), it may be held while its holder waits for a disk or
// for SQL. The mutex is a base, and no field, as clang then knows that who
// holds the one holds the other, and checks these functions too.
class ABSL_LOCKABLE TriedLock : private absl::Mutex {
 public:
  // Whether the caller holds it now. If not, another did.
  bool TryLock() ABSL_EXCLUSIVE_TRYLOCK_FUNCTION(true);
  void Unlock() ABSL_UNLOCK_FUNCTION();

  // How an annotation says that a caller does not hold it. It has no body, as
  // nothing calls it.
  const TriedLock &operator!() const ABSL_ATTRIBUTE_LIFETIME_BOUND;
};

}  // namespace dcfs

#endif  // DCFS_TRIED_LOCK_H_
