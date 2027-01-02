// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_SAID_ONCE_H_
#define DCFS_SAID_ONCE_H_

#include <utility>

#include "absl/base/thread_annotations.h"
#include "absl/container/flat_hash_set.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/not_held.h"

namespace dcfs {

// Clang needs it for the `!mutex_` of an annotation.
using bedrock::operator!;

// What dcfs has said of each Key in this run, for a log line that is written
// once per Key. Its mutex is held for the insert alone: never while a line is
// written, or while the cache or the source is asked.
template <typename Key>
class SaidOnce {
 public:
  // Whether `key` is new here. Of the requests that ask at once about one key,
  // one is told so.
  bool FirstTime(Key key) ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    return said_.insert(std::move(key)).second;
  }

 private:
  absl::Mutex mutex_;
  absl::flat_hash_set<Key> said_ ABSL_GUARDED_BY(mutex_);
};

}  // namespace dcfs

#endif  // DCFS_SAID_ONCE_H_
