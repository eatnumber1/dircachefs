// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/frozen_request.h"

#include <fcntl.h>
#include <linux/fs.h>    // FIFREEZE, FITHAW
#include <sys/socket.h>  // IWYU pragma: keep (AF_UNIX)
#include <sys/types.h>

#include <future>
#include <string>
#include <utility>

#include "absl/cleanup/cleanup.h"
#include "absl/functional/any_invocable.h"
#include "absl/log/log.h"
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

absl::StatusOr<std::string> OutcomeOfHeldChange(
    const std::string &frozen, pid_t daemon,
    absl::AnyInvocable<absl::Status()> change,
    absl::AnyInvocable<absl::Status()> while_held) {
  ASSIGN_OR_RETURN(FileDescriptor filesystem,
                   BackingOpenat(DirFd::kCwd, frozen, O_RDONLY));
  ASSIGN_OR_RETURN(
      auto ends, syscalls::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
  // Before `thaw`, as its end waits for the change.
  std::future<absl::StatusOr<std::string>> outcome;
  RETURN_IF_ERROR(BackingIoctl<FIFREEZE>(filesystem, 0).status());
  absl::Cleanup thaw = [&filesystem] {
    absl::Status thawed = BackingIoctl<FITHAW>(filesystem, 0).status();
    LOG_IF(ERROR, !thawed.ok()) << "FITHAW: " << thawed;
  };
  // In a process of its own, which waitheld watches.
  outcome = std::async(std::launch::async, [&] {
    return InChild([&]() -> absl::StatusOr<std::string> {
      pid_t pid = syscalls::getpid();
      RETURN_IF_ERROR(BackingWrite(ends.first, &pid, sizeof(pid)).status());
      absl::Status changed = change();
      return changed.ok() ? "ok" : ErrnoToErrorName(StatusToErrno(changed));
    });
  });
  pid_t client = 0;
  RETURN_IF_ERROR(BackingRead(ends.second, &client, sizeof(client)).status());
  RETURN_IF_ERROR(
      RunCommand({"/test/data/testutil", "waitheld", absl::StrCat(daemon),
                  frozen, absl::StrCat(client)}));
  RETURN_IF_ERROR(while_held());
  std::move(thaw).Cancel();
  RETURN_IF_ERROR(BackingIoctl<FITHAW>(filesystem, 0).status());
  return outcome.get();
}

}  // namespace dcfs
