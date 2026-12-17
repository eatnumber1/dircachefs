// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/session_loop.h"

#include <poll.h>
#include <sys/poll.h>
#include <sys/types.h>

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "absl/cleanup/cleanup.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "dcfs/backing_door.h"
#include "dcfs/fd.h"
#include "dcfs/interrupts.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "fuse_kernel.h"
#include "fuse_lowlevel.h"

namespace dcfs {
namespace {

// The header of `buf`, read without a size or splice check: libfuse's receive
// refuses a read shorter than one, and DirCacheFS::Init turns spliced reads
// off, so every buffer is in memory.
struct fuse_in_header HeaderOf(const struct fuse_buf &buf) {
  struct fuse_in_header hdr{};
  std::memcpy(&hdr, buf.mem, sizeof(hdr));
  return hdr;
}

// libfuse runs the op handler inside this call, on this thread: the handler
// reads the request's unique from `unique_out`. An interrupt drained inside
// a handler restores the handler's own value.
void Process(struct fuse_session *se, struct fuse_buf *buf,
             uint64_t &unique_out) {
  uint64_t outer = unique_out;
  unique_out = HeaderOf(*buf).unique;
  fuse_session_process_buf(se, buf);
  unique_out = outer;
}

}  // namespace

SessionLoop::SessionLoop(struct fuse_session *se, uint64_t &unique_out)
    : se_(se), unique_out_(unique_out) {}

SessionLoop::~SessionLoop() {
  for (struct fuse_buf &buf : queued_) std::free(buf.mem);
}

absl::Status SessionLoop::Run() {
  struct fuse_buf fbuf = {};
  absl::Cleanup free_fbuf = [&fbuf] { std::free(fbuf.mem); };
  while (true) {
    // The request just served may have poisoned the backing door: then no
    // other is served, even if the session has exited meanwhile.
    RETURN_IF_ERROR(BackingDoor());
    if (fuse_session_exited(se_) != 0) return absl::OkStatus();
    if (queued_.empty()) {
      ASSIGN_OR_RETURN(bool request_ready, WaitForRequest());
      if (!request_ready) continue;
    }
    ASSIGN_OR_RETURN(bool device_open, ServeNext(fbuf));
    if (!device_open) return absl::OkStatus();
  }
}

absl::StatusOr<bool> SessionLoop::ServeNext(struct fuse_buf &fbuf) {
  if (!queued_.empty()) {
    struct fuse_buf next = queued_.front();
    queued_.pop_front();
    Process(se_, &next, unique_out_);
    std::free(next.mem);
    return true;
  }
  int res = fuse_session_receive_buf(se_, &fbuf);
  if (res == -EINTR) return true;
  if (res == 0) return false;
  if (res < 0) return ErrnoToStatus(-res, "fuse_session_receive_buf");
  const uint32_t opcode = HeaderOf(fbuf).opcode;
  Process(se_, &fbuf, unique_out_);
  if (opcode != FUSE_INIT) return true;
  // A refused FUSE_INIT ends the session (libfuse's do_init sets its private
  // se->error to -EPROTO, which fuse_session_loop returns): the only way an
  // INIT ends it.
  if (fuse_session_exited(se_) != 0) {
    return ProducedErrnoToStatus(EPROTO, "The kernel's FUSE_INIT was refused");
  }
  if (on_init_) std::exchange(on_init_, nullptr)();
  return true;
}

absl::StatusOr<bool> SessionLoop::WaitForRequest() {
  if (extra_fd_ == nullptr || !extra_fd_->valid()) return true;
  // The session owns its descriptor.
  BorrowedFd session_fd(fuse_session_fd(se_));
  syscalls::PollEntry fds[] = {{.fd = session_fd.get(), .events = POLLIN},
                               {.fd = *extra_fd_, .events = POLLIN}};
  absl::StatusOr<int> ready = syscalls::poll(fds, absl::InfiniteDuration());
  // A signal (SIGTERM: the session has exited): Run looks again.
  if (!ready.ok() && StatusToErrno(ready.status()) == EINTR) return false;
  RETURN_IF_ERROR(ready.status()) << "polling /dev/fuse";
  if (fds[1].revents != 0) on_readable_();
  return fds[0].revents != 0;
}

void SessionLoop::Begin(fuse_req *req) { serving_.push_back(req); }

void SessionLoop::End() {
  if (!serving_.empty()) serving_.pop_back();
}

bool SessionLoop::Interrupted() {
  if (serving_.empty()) return false;
  Drain();
  return fuse_req_interrupted(serving_.back()) != 0;
}

absl::Status SessionLoop::DropAttributes(uint64_t ino) {
  // A negative offset: the attributes alone (fuse_lowlevel.h).
  constexpr off_t kAttributesOnly = -1;
  if (int err = fuse_lowlevel_notify_inval_inode(se_, ino, kAttributesOnly,
                                                 /*len=*/0);
      err != 0) {
    return ErrnoToStatus(-err, "fuse_lowlevel_notify_inval_inode");
  }
  return absl::OkStatus();
}

void SessionLoop::Drain() {
  // The kernel hands out interrupts before forgets and requests
  // (fuse_dev_do_read), so the drain stops at the first other message: at
  // most one request is read ahead per interruption point, and the rest stay
  // queued in the kernel, where an interrupt or a killed caller can still
  // take them back.
  // The session owns its descriptor.
  BorrowedFd session_fd(fuse_session_fd(se_));
  while (fuse_session_exited(se_) == 0) {
    absl::StatusOr<short> ready = syscalls::poll(session_fd.get(), POLLIN, 0);
    if (!ready.ok()) {
      LOG(WARNING) << "checkpoint: " << ready.status();
      return;
    }
    if ((*ready & POLLIN) == 0) return;
    struct fuse_buf buf = {};
    const int res = fuse_session_receive_buf(se_, &buf);
    if (res <= 0) {  // -EAGAIN (nothing after all), -EINTR, the device gone
      std::free(buf.mem);
      return;
    }
    if (HeaderOf(buf).opcode == FUSE_INTERRUPT) {
      // libfuse's do_interrupt: marks the request it names (or keeps it
      // for one not read yet), and replies nothing.
      Process(se_, &buf, unique_out_);
      std::free(buf.mem);
      continue;
    }
    // Served after the current request (Run). Always in memory:
    // DirCacheFS::Init turns spliced reads off.
    queued_.push_back(buf);
    return;
  }
}

}  // namespace dcfs
