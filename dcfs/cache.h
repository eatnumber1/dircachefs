// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Who may change the cache database: whoever has its write lock. So a change
// of two rows, or of a row and of what is in memory about it, is one step for
// every other request.
#ifndef DCFS_CACHE_H_
#define DCFS_CACHE_H_

#include "absl/base/attributes.h"
#include "absl/base/thread_annotations.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/sqlite.h"
#include "dcfs/disk_wait.h"

namespace dcfs {

// The cache database, behind its write lock.
class Cache {
 public:
  // `db` outlives it.
  explicit Cache(sqlite3::Connection &db ABSL_ATTRIBUTE_LIFETIME_BOUND)
      : db_(db) {}

 private:
  friend class WriteLock;

  absl::Mutex mutex_;
  sqlite3::Connection &db_ ABSL_GUARDED_BY(mutex_);
};

// Holds the write lock while it lives: a local variable of a plain function,
// for one transaction. A coroutine may not hold it: at each co_await another
// request may run on this thread, which would wait for it for ever.
//
// It takes the permission to wait for a disk of the source, as all who want
// the lock would wait too. The cache's own disk is another matter: a commit
// waits for that. It also takes what a second one needs, so clang refuses one
// inside the other.
class ABSL_SCOPED_LOCKABLE WriteLock {
 public:
  explicit WriteLock(Cache &cache ABSL_ATTRIBUTE_LIFETIME_BOUND)
      ABSL_EXCLUSIVE_LOCK_FUNCTION(cache.mutex_)
      // Not ABSL_UNLOCK_FUNCTION: after that clang does not give it back.
      __attribute__((release_capability(kMayWaitForDisk)))
      : mutex_(cache.mutex_), db_(Locked(cache)) {}
  ~WriteLock() ABSL_UNLOCK_FUNCTION() { mutex_.unlock(); }
  WriteLock(const WriteLock &) = delete;
  WriteLock &operator=(const WriteLock &) = delete;
  WriteLock(WriteLock &&) = delete;
  WriteLock &operator=(WriteLock &&) = delete;

  // The connection that writes.
  sqlite3::Connection &db() const { return db_; }

 private:
  static sqlite3::Connection &Locked(Cache &cache)
      ABSL_EXCLUSIVE_LOCK_FUNCTION(cache.mutex_) {
    cache.mutex_.lock();
    return cache.db_;
  }

  absl::Mutex &mutex_;
  sqlite3::Connection &db_;
};

}  // namespace dcfs

#endif  // DCFS_CACHE_H_
