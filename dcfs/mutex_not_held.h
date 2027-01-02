// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How a function says to clang that its caller must not hold a mutex.
#ifndef DCFS_MUTEX_NOT_HELD_H_
#define DCFS_MUTEX_NOT_HELD_H_

#include "absl/synchronization/mutex.h"

namespace dcfs {

// clang's -Wthread-safety-negative reads `!mutex_` in an annotation through an
// operator! that answers the mutex itself, which absl::Mutex lacks (clang's
// thread safety analysis documentation, "Negative capabilities"). It has no
// body, as an annotation is never run.
const absl::Mutex &operator!(const absl::Mutex &mutex);

}  // namespace dcfs

#endif  // DCFS_MUTEX_NOT_HELD_H_
