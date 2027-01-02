// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// One request at a time for each object, over whatever its holder waits for.
#ifndef DCFS_OBJECT_ORDER_H_
#define DCFS_OBJECT_ORDER_H_

#include <memory>
#include <utility>

#include "absl/base/attributes.h"
#include "absl/base/thread_annotations.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "dcfs/disk_wait.h"
#include "dcfs/metadata_cache.h"
#include "ringwork/co.h"
#include "ringwork/mutex.h"

namespace dcfs {

// An order of point 3 of docs/rules/design/coroutine-ready-rules.md that each
// object has for itself, whether it is open in dcfs or not. Who waits is
// suspended, and they get it in the order in which they asked. Nobody asks
// again for what they hold.
class ObjectOrder {
  // The lock of one object, and how many hold it or wait for it.
  struct Turn {
    co::Mutex mutex;
    int users = 0;
  };
  // One of a turn's users.
  class User {
   public:
    User(ObjectOrder &order ABSL_ATTRIBUTE_LIFETIME_BOUND, InodeId id);
    ~User();
    User(User &&other) noexcept;
    User &operator=(User &&) = delete;
    User(const User &) = delete;
    User &operator=(const User &) = delete;
    co::Mutex &mutex() const { return turn_->mutex; }

   private:
    ObjectOrder *order_;
    InodeId id_;
    Turn *turn_;
  };

 public:
  // An object's order, until it goes.
  class Held {
   private:
    friend class ObjectOrder;
    Held(User user, co::Mutex::Held lock)
        : user_(std::move(user)), lock_(std::move(lock)) {}
    // The lock goes first, as it is in what the last user deletes.
    User user_;
    co::Mutex::Held lock_;
  };

  // The order of `id`. An error means that the request was cancelled first.
  // Not under the write lock, whose owner its holder may wait for.
  co::Co<absl::StatusOr<Held>> Take(InodeId id)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

 private:
  absl::Mutex mutex_;
  // Those that somebody holds or waits for.
  absl::flat_hash_map<InodeId, std::unique_ptr<Turn>> turns_
      ABSL_GUARDED_BY(mutex_);
};

}  // namespace dcfs

#endif  // DCFS_OBJECT_ORDER_H_
