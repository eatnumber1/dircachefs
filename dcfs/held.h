// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_HELD_H_
#define DCFS_HELD_H_

#include <atomic>
#include <concepts>
#include <cstddef>
#include <type_traits>
#include <utility>

#include "absl/base/attributes.h"
#include "absl/base/nullability.h"

namespace dcfs {

// An object and how many have it.
template <typename T>
struct HeldBox {
  T value;
  std::atomic<int> holders = 1;
};

// Something of a table that requests use, or nothing. It is there until the
// table and each request have let go of their Held of it.
//
// Shared: a request waits for the disk while others change the table, and none
// of them knows which is the last to need the object. A request keeps its Held
// over the wait, not a reference into the table. (-Wdangling finds a reference
// that outlives its Held.)
//
// Not a std::shared_ptr: crux runs out of memory on its control block.
// Proved: //tools/parser_proof:held_proof_test
template <typename T>
class Held {
 public:
  Held() = default;
  explicit Held(std::remove_const_t<T> value)
      : box_(new Box{.value = std::move(value)}) {}
  Held(const Held &other) : box_(other.box_) { Count(); }
  // The same object, to read.
  template <typename U>
    requires std::same_as<const U, T>
  // NOLINTNEXTLINE(google-explicit-constructor): as a T * to a const T *.
  Held(const Held<U> &other) : box_(other.box_) {
    Count();
  }
  Held(Held &&other) noexcept : box_(std::exchange(other.box_, nullptr)) {}
  // A copy is made by name: `held = Held(other)`.
  Held &operator=(const Held &) = delete;
  Held &operator=(Held &&other) noexcept {
    Held taken(std::move(other));
    std::swap(box_, taken.box_);
    return *this;
  }
  ~Held() { LetGo(); }

// clang cannot prove the attribute here: it does not know that what box_ points
// at stays with it.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wlifetime-safety-lifetimebound-violation"
  T &operator*() const ABSL_ATTRIBUTE_LIFETIME_BOUND { return box_->value; }
  T *absl_nonnull operator->() const ABSL_ATTRIBUTE_LIFETIME_BOUND {
    return &box_->value;
  }
  // Null for nothing.
  T *absl_nullable get() const ABSL_ATTRIBUTE_LIFETIME_BOUND {
    return box_ == nullptr ? nullptr : &box_->value;
  }
#pragma clang diagnostic pop
  bool operator==(const Held &other) const = default;
  bool operator==(std::nullptr_t) const { return box_ == nullptr; }

  void LetGo() {
    Box *box = std::exchange(box_, nullptr);
    if (box == nullptr) return;
    // What the others did to the object comes before its end.
    if (box->holders.fetch_sub(1, std::memory_order_acq_rel) == 1) End(box);
  }

 private:
  template <typename U>
  friend class Held;
  using Box = HeldBox<std::remove_const_t<T>>;

  // Apart, so that the callers of LetGo have no more than the count.
  ABSL_ATTRIBUTE_NOINLINE static void End(Box *absl_nonnull box) { delete box; }

  void Count() {
    if (box_ != nullptr) box_->holders.fetch_add(1, std::memory_order_relaxed);
  }

  Box *absl_nullable box_ = nullptr;
};

}  // namespace dcfs

#endif  // DCFS_HELD_H_
