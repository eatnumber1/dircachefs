// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/object_order.h"

#include <memory>
#include <utility>

#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "dcfs/metadata_cache.h"
#include "ringwork/co.h"
#include "ringwork/mutex.h"
#include "ringwork/status_macros.h"

namespace dcfs {

ObjectOrder::User::User(ObjectOrder &order, InodeId id)
    : order_(&order), id_(id) {
  absl::MutexLock lock(order.mutex_);
  std::unique_ptr<Turn> &turn = order.turns_[id];
  if (turn == nullptr) turn = std::make_unique<Turn>();
  ++turn->users;
  turn_ = turn.get();
}

ObjectOrder::User::User(User &&other) noexcept
    : order_(std::exchange(other.order_, nullptr)),
      id_(other.id_),
      turn_(other.turn_) {}

ObjectOrder::User::~User() {
  if (order_ == nullptr) return;
  absl::MutexLock lock(order_->mutex_);
  if (--turn_->users == 0) order_->turns_.erase(id_);
}

co::Co<absl::StatusOr<ObjectOrder::Held>> ObjectOrder::Take(InodeId id) {
  User user(*this, id);
  CO_ASSIGN_OR_RETURN(co::Mutex::Held lock, co_await user.mutex().Lock());
  co_return Held(std::move(user), std::move(lock));
}

}  // namespace dcfs
