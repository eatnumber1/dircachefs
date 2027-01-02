// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Who may wait for a disk of the source: whoever has the permission, which the
// write lock of the cache takes away. Otherwise each request that changes
// something waits for that disk too, which may have to spin up first.
#ifndef DCFS_DISK_WAIT_H_
#define DCFS_DISK_WAIT_H_

#include <span>
#include <string>
#include <utility>

#include "absl/base/attributes.h"
#include "absl/base/thread_annotations.h"
#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"

namespace dcfs {

// The permission to wait for a disk. It locks nothing: to clang alone it is a
// lock. A function that may reach the backing filesystem requires it, and so
// does each that calls it:
//   absl::Status SetAttr(Context &ctx, ...)
//       ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// Clang does not check a call through a base class or std::visit: what is
// called so takes the permission where it begins. A coroutine needs it where it
// is made, which is where it is awaited, or to be run (AnswerAtOnce).
class ABSL_LOCKABLE DiskWait {};
inline constexpr DiskWait kMayWaitForDisk;

struct MountRequest;

// Only what begins with no lock can make one: its friends, which begin to serve
// a request or are a program's start. Whoever it is given to may wait for a
// disk too. Clang believes AssertMayWaitForDisk, also under the write lock, so
// it says it once, as it begins.
class NoLockHeld {
 public:
  NoLockHeld(NoLockHeld &&) = delete;
  NoLockHeld &operator=(NoLockHeld &&) = delete;
  NoLockHeld(const NoLockHeld &) = delete;
  NoLockHeld &operator=(const NoLockHeld &) = delete;
  ~NoLockHeld() = default;

  // From here on the caller may wait for a disk. (No scoped object can say so:
  // for -Wthread-safety-negative each caller would have to lack the
  // permission.)
  void AssertMayWaitForDisk() const
      ABSL_ASSERT_EXCLUSIVE_LOCK(kMayWaitForDisk) {}

 private:
  friend class FuseDispatch;
  friend absl::StatusOr<int> RunDaemon(const MountRequest &request);
  friend int FsckMain(std::span<const std::string> words);

  NoLockHeld() = default;
};

template <typename Signature>
class DiskRef;

// A function passed on that may wait for a disk: clang does not ask who calls
// an absl::FunctionRef.
template <typename Result, typename... Arguments>
class DiskRef<Result(Arguments...)> {
 public:
  explicit DiskRef(absl::FunctionRef<Result(Arguments...)> call
                       ABSL_ATTRIBUTE_LIFETIME_BOUND)
      : call_(call) {}
  Result operator()(Arguments... arguments) const
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
    return call_(std::forward<Arguments>(arguments)...);
  }

 private:
  absl::FunctionRef<Result(Arguments...)> call_;
};

}  // namespace dcfs

#endif  // DCFS_DISK_WAIT_H_
