// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_FROZEN_REQUEST_H_
#define TEST_QEMU_GUEST_FROZEN_REQUEST_H_

#include <sys/types.h>

#include <future>
#include <memory>
#include <string>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace dcfs {

// A filesystem that FIFREEZE holds until Thaw(), or until this goes.
class FrozenFilesystem {
 public:
  // Freezes the one mounted at `mount_point`.
  static absl::StatusOr<FrozenFilesystem> Freeze(
      const std::string &mount_point);
  ~FrozenFilesystem();
  FrozenFilesystem(FrozenFilesystem &&other) noexcept
      : filesystem_(std::move(other.filesystem_)),
        frozen_(std::exchange(other.frozen_, false)) {}
  FrozenFilesystem &operator=(FrozenFilesystem &&) = delete;
  FrozenFilesystem(const FrozenFilesystem &) = delete;
  FrozenFilesystem &operator=(const FrozenFilesystem &) = delete;

  absl::Status Thaw();

 private:
  explicit FrozenFilesystem(FileDescriptor filesystem)
      : filesystem_(std::move(filesystem)) {}

  FileDescriptor filesystem_;
  bool frozen_ = true;
};

// A change through dcfs, made by a process of its own while a frozen filesystem
// holds the daemon in it. The destructor waits for the change, so declare this
// before the FrozenFilesystem, which must go first. The test has
// //tools/base:testutil in its data.
class HeldChange {
 public:
  static absl::StatusOr<std::unique_ptr<HeldChange> absl_nonnull> Start(
      absl::AnyInvocable<absl::Status()> change);

  // Returns once the freeze of the filesystem mounted at `frozen` holds the
  // daemon `daemon` in the change, or fails when it no longer can.
  absl::Status AwaitHeld(pid_t daemon, const std::string &frozen) const;

  // Waits for the change: "ok" or an errno's name.
  absl::StatusOr<std::string> Outcome() { return outcome_.get(); }

 private:
  HeldChange() = default;

  pid_t client_ = 0;
  std::future<absl::StatusOr<std::string>> outcome_;
};

// Freezes the filesystem mounted at `frozen`, runs `change`, a change through
// the dcfs whose daemon is `daemon`, and calls `while_held` once the freeze
// holds the daemon in that change: in phase 1 when it is the cache's
// filesystem, in phase 2 when it is the backing one. Then thaws the filesystem.
// The outcome of `change`: "ok" or an errno's name.
absl::StatusOr<std::string> OutcomeOfHeldChange(
    const std::string &frozen, pid_t daemon,
    absl::AnyInvocable<absl::Status()> change,
    absl::AnyInvocable<absl::Status()> while_held);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_FROZEN_REQUEST_H_
