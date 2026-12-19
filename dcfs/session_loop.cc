// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/session_loop.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/poll.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <utility>

#include "absl/cleanup/cleanup.h"
#include "absl/container/inlined_vector.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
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

// F1583: a request a poll saw leaves /dev/fuse if its caller is killed first
// (fs/fuse/dev.c:fuse_remove_pending_req, Linux v7.3-rc7; kernel_facts_test.cc:
// AKilledCallersUnreadRequestLeavesTheDevice), and a blocking read then
// sleeps until the next message (fuse_dev_do_read): in a drain, with the
// request being served unanswered. libfuse opens the device blocking
// (3.18.2 lib/mount.c:fuse_mount_sys); non-blocking, the read fails with
// EAGAIN, which libfuse returns unlogged (_fuse_session_receive_buf). Every
// wait for a message is then WaitForRequest's poll.
absl::Status SetNonBlocking(const FileDescriptor &device) {
  ASSIGN_OR_RETURN(int flags, syscalls::fcntl<F_GETFL>(device));
  return syscalls::fcntl<F_SETFL>(device, flags | O_NONBLOCK);
}

// `fd` to poll if it is set and valid (AddOnReadable), else none: poll then
// ignores the entry.
// chosen: room for /dev/fuse and main.cc's three extras without a heap
// allocation.
constexpr size_t kInlinePolled = 4;

absl::optional_ref<const FileDescriptor> Pollable(const FileDescriptor *fd) {
  if (fd == nullptr || !fd->valid()) return std::nullopt;
  return *fd;
}

}  // namespace

SessionLoop::SessionLoop(struct fuse_session *se, uint64_t &unique_out)
    : se_(se), unique_out_(unique_out) {}

SessionLoop::~SessionLoop() {
  for (struct fuse_buf &buf : queued_) std::free(buf.mem);
}

absl::Status SessionLoop::Run() {
  // The session owns its descriptor.
  BorrowedFd session_fd(fuse_session_fd(se_));
  RETURN_IF_ERROR(SetNonBlocking(session_fd.get()));
  struct fuse_buf fbuf = {};
  absl::Cleanup free_fbuf = [&fbuf] { std::free(fbuf.mem); };
  while (true) {
    if (fuse_session_exited(se_) != 0) return absl::OkStatus();
    if (queued_.empty()) {
      ASSIGN_OR_RETURN(bool request_ready, WaitForRequest());
      RETURN_IF_ERROR(CheckEnd());
      if (!request_ready) continue;
    } else {
      // A request read ahead waits for no poll; an extra readable now is
      // served before it all the same, as before one the poll would report
      // (a change of the kernel's writeback settings is read before the
      // request is decided on).
      RETURN_IF_ERROR(ServeReadyExtras());
      RETURN_IF_ERROR(CheckEnd());
    }
    ASSIGN_OR_RETURN(bool device_open, ServeNext(fbuf));
    RETURN_IF_ERROR(CheckEnd());
    if (!device_open) return absl::OkStatus();
  }
}

absl::Status SessionLoop::CheckEnd() {
  return end_check_ ? end_check_() : absl::OkStatus();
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
  // -EAGAIN: what the poll saw readable was taken back (SetNonBlocking); Run
  // polls again, which waits for the next message.
  if (res == -EINTR || res == -EAGAIN) return true;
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
  // The only wait for a message: the device is non-blocking (SetNonBlocking).
  return PollAndServeExtras(/*with_device=*/true, absl::InfiniteDuration());
}

absl::Status SessionLoop::ServeReadyExtras() {
  return PollAndServeExtras(/*with_device=*/false, absl::ZeroDuration())
      .status();
}

absl::StatusOr<bool> SessionLoop::PollAndServeExtras(bool with_device,
                                                     absl::Duration timeout) {
  // The session owns its descriptor.
  BorrowedFd session_fd(fuse_session_fd(se_));
  // /dev/fuse first (an entry with no descriptor, ignored, without it),
  // then the extras.
  absl::InlinedVector<syscalls::PollEntry, kInlinePolled> fds = {
      {.fd = with_device
                 ? absl::optional_ref<const FileDescriptor>(session_fd.get())
                 : std::nullopt,
       .events = POLLIN}};
  for (const Extra &extra : extras_) {
    fds.push_back({.fd = Pollable(extra.fd), .events = POLLIN});
  }
  absl::StatusOr<int> ready = syscalls::poll(fds, timeout);
  // A signal (SIGTERM: the session has exited) before anything was ready:
  // nothing was read or served, so nothing is lost. Run goes on: after a
  // wait it looks at the session again; before a request read ahead it
  // serves that request next.
  if (!ready.ok() && StatusToErrno(ready.status()) == EINTR) return false;
  RETURN_IF_ERROR(ready.status()) << "polling /dev/fuse and the extras";
  for (size_t i = 0; i < extras_.size(); ++i) {
    if (fds[i + 1].revents != 0) extras_[i].on_readable();
  }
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
  int err = fuse_lowlevel_notify_inval_inode(se_, ino, kAttributesOnly,
                                             /*len=*/0);
  // ENOENT: the kernel holds no inode of `ino`, so it caches nothing of it
  // (fs/fuse/inode.c:fuse_reverse_inval_inode's fuse_ilookup, Linux
  // v7.3-rc7): an object a change replaced or removed that the kernel never
  // looked up, or has forgotten. Nothing is left to drop.
  if (err != 0 && err != -ENOENT) {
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
    // The poll spares the read, and libfuse's allocation of a whole request
    // buffer for it, when nothing is there. It promises nothing: what it saw
    // can be taken back before the read, which on the non-blocking device
    // (SetNonBlocking) then fails with -EAGAIN.
    absl::StatusOr<short> ready = syscalls::poll(session_fd.get(), POLLIN, 0);
    if (!ready.ok()) {
      LOG(WARNING) << "checkpoint: " << ready.status();
      return;
    }
    if ((*ready & POLLIN) == 0) return;
    struct fuse_buf buf = {};
    const int res = fuse_session_receive_buf(se_, &buf);
    if (res <= 0) {  // -EAGAIN (taken back), -EINTR, the device gone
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
