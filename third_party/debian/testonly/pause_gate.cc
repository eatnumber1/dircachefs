// SPDX-License-Identifier: MIT
#include "third_party/debian/testonly/pause_gate.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>

#include <array>
#include <string>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"

namespace dcfs::lane_rootfs {

absl::StatusOr<PauseGate> PauseGate::Make(std::string path) {
  RETURN_IF_ERROR(syscalls::mknodat(DirFd::Cwd(), path, S_IFIFO | 0600, 0));
  // fifo(7): "opening for read-only succeeds even if no one has opened on
  // the write side yet". With a reader there, the program's open for writing
  // does not wait either.
  ASSIGN_OR_RETURN(FileDescriptor fifo,
                   syscalls::open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC));
  return PauseGate(std::move(path), std::move(fifo));
}

absl::Status PauseGate::Wait(pid_t pid) {
  // pidfd_open(2): the descriptor polls readable once the process has
  // exited, a zombie not yet waited for included (fs/pidfs.c, pidfd_poll:
  // its exit_state). The FIFO polls readable once the byte is there; it
  // reports no POLLHUP before a writer has come and gone (fs/pipe.c,
  // pipe_poll).
  ASSIGN_OR_RETURN(const FileDescriptor process, syscalls::pidfd_open(pid));
  std::array<syscalls::PollEntry, 2> fds = {{
      {.fd = fifo_, .events = POLLIN},
      {.fd = process, .events = POLLIN},
  }};
  RETURN_IF_ERROR(syscalls::poll(fds, absl::InfiniteDuration()).status());
  if ((fds[0].revents & POLLIN) != 0) {
    char byte = 0;
    ASSIGN_OR_RETURN(const size_t n, syscalls::read(fifo_, &byte, 1));
    if (n == 1) return absl::OkStatus();
  }
  return absl::FailedPreconditionError(
      absl::StrCat("process ", pid, " ended before its pause point"));
}

}  // namespace dcfs::lane_rootfs
