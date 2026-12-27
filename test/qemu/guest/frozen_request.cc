// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/frozen_request.h"

#include <fcntl.h>
#include <linux/fs.h>    // FIFREEZE, FITHAW
#include <sys/socket.h>  // IWYU pragma: keep (AF_UNIX)
#include <sys/types.h>

#include <future>
#include <memory>
#include <string>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep (FIFREEZE's)
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/process.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {

absl::StatusOr<FrozenFilesystem> FrozenFilesystem::Freeze(
    const std::string &mount_point) {
  ASSIGN_OR_RETURN(FileDescriptor filesystem,
                   BackingOpenat(DirFd::kCwd, mount_point, O_RDONLY));
  RETURN_IF_ERROR(BackingIoctl<FIFREEZE>(filesystem, 0).status());
  return FrozenFilesystem(std::move(filesystem));
}

FrozenFilesystem::~FrozenFilesystem() {
  if (frozen_) LogIfFailed(Thaw(), "FITHAW");
}

absl::Status FrozenFilesystem::Thaw() {
  frozen_ = false;
  return BackingIoctl<FITHAW>(filesystem_, 0).status();
}

absl::StatusOr<std::unique_ptr<HeldChange> absl_nonnull> HeldChange::Start(
    absl::AnyInvocable<absl::Status()> change) {
  ASSIGN_OR_RETURN(
      auto ends, syscalls::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
  std::unique_ptr<HeldChange> held(new HeldChange);
  // In a process of its own, which waitheld watches.
  held->outcome_ = std::async(
      std::launch::async,
      [make = std::move(change), told = std::move(ends.first)]() mutable {
        return InChild([&]() -> absl::StatusOr<std::string> {
          pid_t pid = syscalls::getpid();
          RETURN_IF_ERROR(BackingWrite(told, &pid, sizeof(pid)).status());
          absl::Status changed = make();
          return changed.ok() ? "ok" : ErrnoToErrorName(StatusToErrno(changed));
        });
      });
  RETURN_IF_ERROR(
      BackingRead(ends.second, &held->client_, sizeof(held->client_)).status());
  return held;
}

absl::Status HeldChange::AwaitHeld(pid_t daemon,
                                   const std::string &frozen) const {
  return RunCommand({"/test/data/testutil", "waitheld", absl::StrCat(daemon),
                     frozen, absl::StrCat(client_)});
}

absl::StatusOr<std::string> OutcomeOfHeldChange(
    const std::string &frozen, pid_t daemon,
    absl::AnyInvocable<absl::Status()> change,
    absl::AnyInvocable<absl::Status()> while_held) {
  std::unique_ptr<HeldChange> held;
  ASSIGN_OR_RETURN(FrozenFilesystem filesystem,
                   FrozenFilesystem::Freeze(frozen));
  ASSIGN_OR_RETURN(held, HeldChange::Start(std::move(change)));
  RETURN_IF_ERROR(held->AwaitHeld(daemon, frozen));
  RETURN_IF_ERROR(while_held());
  RETURN_IF_ERROR(filesystem.Thaw());
  return held->Outcome();
}

absl::StatusOr<FrozenFilesystem> HoldBeforePhase3(
    const std::string &backing, const std::string &cache, pid_t daemon,
    absl::AnyInvocable<absl::Status()> change,
    absl::AnyInvocable<absl::Status()> in_phase_2,
    std::unique_ptr<HeldChange> absl_nullable &held) {
  ASSIGN_OR_RETURN(FrozenFilesystem source, FrozenFilesystem::Freeze(backing));
  ASSIGN_OR_RETURN(held, HeldChange::Start(std::move(change)));
  RETURN_IF_ERROR(held->AwaitHeld(daemon, backing));
  ASSIGN_OR_RETURN(FrozenFilesystem frozen, FrozenFilesystem::Freeze(cache));
  // Now, as a freeze of a btrfs whose disk drops writes makes it read-only.
  RETURN_IF_ERROR(in_phase_2());
  RETURN_IF_ERROR(source.Thaw());
  RETURN_IF_ERROR(held->AwaitHeld(daemon, cache));
  return frozen;
}

}  // namespace dcfs
