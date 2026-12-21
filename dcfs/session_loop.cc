// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/session_loop.h"

// include-cleaner attributes sigset_t to this header, not <signal.h>.
#include <bits/types/sigset_t.h>
// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <fcntl.h>
#include <poll.h>
// sigemptyset, sigaddset and the SIG* names: include-cleaner looks for them
// in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the declarations' header.
#include <signal.h>
#include <sys/poll.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <utility>
#include <variant>

#include "absl/cleanup/cleanup.h"
#include "absl/container/inlined_vector.h"
#include "absl/functional/overload.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "dcfs/backing.h"
#include "dcfs/fd.h"
#include "dcfs/fuse_request.h"
#include "dcfs/fuse_wire.h"
#include "dcfs/ret_check.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/termination_signals.h"
#include "fuse_kernel.h"
#include "fuse_lowlevel.h"

namespace dcfs {
namespace {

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
// chosen: room for /dev/fuse, main.cc's three extras and the termination
// signals without a heap allocation.
constexpr size_t kInlinePolled = 5;

absl::optional_ref<const FileDescriptor> Pollable(const FileDescriptor *fd) {
  if (fd == nullptr || !fd->valid()) return std::nullopt;
  return *fd;
}

// The signals that end the session (dcfs/termination_signals.h, whose
// handlers serve the time outside Run).
sigset_t TeardownSignals() {
  sigset_t set;
  // Fail only for a null set or an invalid signal (sigsetops(3)).
  sigemptyset(&set);
  sigaddset(&set, SIGHUP);
  sigaddset(&set, SIGINT);
  sigaddset(&set, SIGTERM);
  return set;
}

// The bytes a read filled of libfuse's buffer `buf`: in memory, since
// DirCacheFS::Init turns spliced reads off.
std::span<const char> MessageIn(const struct fuse_buf &buf, size_t size) {
  return {static_cast<const char *>(buf.mem), size};
}

}  // namespace

absl::Status DeviceReplySink::Write(std::span<const struct iovec> parts) {
  // The session owns its descriptor.
  BorrowedFd device(fuse_session_fd(se_));
  // Whole or not at all, as libfuse 3.18.2 relied on too
  // (lib/fuse_lowlevel.c:fuse_write_msg_dev).
  return WriteFuseDevice(device.get(), parts);
}

SessionLoop::SessionLoop(struct fuse_session *se, uint64_t &unique_out,
                         ReplySink &sink, RequestHandler &handler,
                         TerminationFlag &termination)
    : se_(se),
      unique_out_(unique_out),
      sink_(sink),
      handler_(handler),
      termination_(termination) {}

SessionLoop::~SessionLoop() {
  for (ReadAhead &read_ahead : queued_) std::free(read_ahead.buf.mem);
}

absl::Status SessionLoop::Run() {
  // While Run runs, the termination signals are never delivered to a handler
  // on this thread (dcfs makes no other thread; a sanitizer runtime's
  // blocks them), so they stay pending until the loop reads them from signals_,
  // which its every poll watches: a signal can neither be spent between the
  // look at Ended and the wait, nor wait behind a stream of requests. One
  // delivered before this block has set the termination flag already
  // (dcfs/termination_signals.h), which the first look sees.
  // pthread_sigmask(3) fails only with EINVAL, for an invalid `how`.
  ASSIGN_OR_RETURN(mask_before_run_,
                   syscalls::pthread_sigmask_old(SIG_BLOCK, TeardownSignals()));
  // A signal still pending (one that came after the last poll) is delivered
  // here to the daemon's handler, which sets the flag again.
  absl::Cleanup restore_mask = [this] {
    syscalls::pthread_sigmask(SIG_SETMASK, mask_before_run_).IgnoreError();
  };
  // EMFILE, ENFILE, ENOMEM (signalfd(2)): the loop cannot learn of a signal.
  ASSIGN_OR_RETURN(signals_, syscalls::signalfd(TeardownSignals()),
                   _ << "watching for the termination signals");
  absl::Cleanup close_signals = [this] { signals_ = FileDescriptor(); };
  // The session owns its descriptor.
  BorrowedFd session_fd(fuse_session_fd(se_));
  RETURN_IF_ERROR(SetNonBlocking(session_fd.get()));
  struct fuse_buf fbuf = {};
  absl::Cleanup free_fbuf = [&fbuf] { std::free(fbuf.mem); };
  while (true) {
    // A request read ahead has left the kernel: it is answered even after
    // the session has ended, or its caller would get no reply.
    if (Ended() && queued_.empty()) {
      return NothingLeftUnanswered();
    }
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
    // ServeNext reads, and so finds the device gone, only with nothing
    // queued.
    if (!device_open) return NothingLeftUnanswered();
  }
}

absl::Status SessionLoop::NothingLeftUnanswered() const {
  // Invariant: the table holds the requests read ahead (queued_) and,
  // during a serve, the one served; every message served leaves it
  // (ServeMessage). So with none queued and none being served, it is
  // empty: a request in it would be one read and never answered.
  RET_CHECK(unanswered_.empty())
      << unanswered_.size() << " requests read and not answered";
  return absl::OkStatus();
}

absl::Status SessionLoop::CheckEnd() {
  return end_check_ ? end_check_() : absl::OkStatus();
}

absl::StatusOr<bool> SessionLoop::ServeNext(struct fuse_buf &fbuf) {
  if (!queued_.empty()) {
    ReadAhead next = queued_.front();
    queued_.pop_front();
    ServeMessage(MessageIn(next.buf, next.size));
    std::free(next.buf.mem);
    return true;
  }
  int res = fuse_session_receive_buf(se_, &fbuf);
  // -EAGAIN: what the poll saw readable was taken back (SetNonBlocking); Run
  // polls again, which waits for the next message.
  if (res == -EINTR || res == -EAGAIN) return true;
  if (res == 0) return false;
  if (res < 0) return ErrnoToStatus(-res, "fuse_session_receive_buf");
  std::span<const char> message = MessageIn(fbuf, static_cast<size_t>(res));
  absl::StatusOr<RequestHeader> header = DecodeRequestHeader(message);
  ServeMessage(message);
  if (!header.ok() || header->opcode != FUSE_INIT) return true;
  // An INIT that left the session awaiting one ends it with EPROTO: one
  // libfuse refused (its do_init sets its private se->error to -EPROTO,
  // which fuse_session_loop returns, and exits the session), or one the
  // decoder refused and Refuse answered EIO. Nothing more is read, and
  // mount.dcfs's wrapper is never told that dcfs is serving. An INIT the
  // decoder refuses after an answered one (state_ stays kInitialized) ends
  // nothing: on_init_ has run already.
  if (state_ != SessionState::kInitialized) {
    return ProducedErrnoToStatus(EPROTO, "The kernel's FUSE_INIT was refused");
  }
  if (on_init_) std::exchange(on_init_, nullptr)();
  return true;
}

void SessionLoop::ServeMessage(std::span<const char> message) {
  absl::StatusOr<RequestHeader> header = DecodeRequestHeader(message);
  if (!header.ok()) {
    // No request to answer: libfuse's read refuses a message shorter than a
    // header (3.18.2 _fuse_session_receive_buf), and the kernel's len is the
    // message's (fs/fuse/dev.c:fuse_copy_args, Linux v7.3-rc7), so a
    // message whose len is not is none the kernel framed, and its unique
    // names no request it waits on.
    if (!std::exchange(header_refusal_logged_, true)) {
      LOG(ERROR) << header.status() << " (said once)";
    }
    return;
  }
  // The handler reads the request's unique from `unique_out`, the same the
  // header gives FuseRequest; a message served inside another's handler
  // (none in the daemon: a drain serves only INTERRUPTs, which run no
  // handler) restores its value. And whatever the message is, it is
  // answered (by the handler, Refuse or libfuse) or awaits no answer once
  // this returns: it leaves the table, which the drain entered it in if it
  // read it ahead.
  uint64_t outer = std::exchange(unique_out_, header->unique);
  absl::Cleanup served = [&] {
    unanswered_.erase(header->unique);
    unique_out_ = outer;
  };
  absl::StatusOr<DecodedRequest> decoded = Decode(message);
  if (!decoded.ok()) {
    Refuse(*header, decoded.status());
    return;
  }
  std::visit(absl::Overload{[&](const InitRequest &) {
                              ProcessInLibfuse(message);
                              // A refused INIT ends the session (ServeNext).
                              // libfuse's own flag, which only its refusal
                              // sets here (_do_init's fuse_session_exit):
                              // nothing else in dcfs sets it, and its read
                              // sets it on ENODEV only after the INIT.
                              if (fuse_session_exited(se_) == 0) {
                                state_ = SessionState::kInitialized;
                              }
                            },
                            [&](const DestroyRequest &) {
                              ProcessInLibfuse(message);
                              state_ = SessionState::kAwaitingInit;
                            },
                            [&](const InterruptRequest &interrupt) {
                              MarkInterrupted(interrupt.target);
                            },
                            [&](const auto &) {
                              unanswered_.try_emplace(header->unique, false);
                              handler_.Serve(*decoded, sink_);
                            }},
             decoded->body);
}

absl::StatusOr<DecodedRequest> SessionLoop::Decode(
    std::span<const char> message) const {
  return DecodeDeviceMessage(message, state_);
}

void SessionLoop::ProcessInLibfuse(std::span<const char> message) {
  // No flag: a buffer in memory (fuse_buf_flags has no zero enumerator).
  // libfuse reads it only (fuse_session_process_buf takes it const).
  struct fuse_buf buf = {.size = message.size(),
                         .flags = static_cast<fuse_buf_flags>(0),
                         .mem = const_cast<char *>(message.data())};
  fuse_session_process_buf(se_, &buf);
}

void SessionLoop::Refuse(const RequestHeader &header,
                         const absl::Status &refusal) {
  // No correct kernel sends what the decoder refuses (dcfs/fuse_wire.h,
  // DecodeDeviceMessage): one kind from a faulty one would come again and
  // again, so once per opcode.
  if (refusals_logged_.insert(header.opcode).second) {
    LOG(ERROR) << refusal << " (said once for this opcode)";
  }
  if (!AwaitsReply(header.opcode)) return;
  WireBytes<kFuseOutHeaderSize> reply =
      EncodeErrorReply(header.unique, ReplyError::Of<EIO>());
  std::array<struct iovec, 1> parts = {
      {{.iov_base = reply.data(), .iov_len = reply.size()}}};
  absl::Status written = sink_.Write(parts);
  LOG_IF(WARNING, !written.ok())
      << "answering a refused message " << header.unique << ": " << written;
}

void SessionLoop::MarkInterrupted(uint64_t target) {
  if (auto it = unanswered_.find(target); it != unanswered_.end()) {
    it->second = true;
    return;
  }
  // The kernel queues an interrupt only for a request a daemon has read and
  // takes it back when the request is answered (the top of session_loop.h):
  // a kernel fault, said once.
  if (!std::exchange(stray_interrupt_logged_, true)) {
    LOG(WARNING) << "a FUSE_INTERRUPT of no request read and not answered "
                    "(unique "
                 << target << "), which no correct kernel sends: dropped (said "
                 << "once)";
  }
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
  // The termination signals, last (Run).
  fds.push_back({.fd = Pollable(&signals_), .events = POLLIN});
  absl::StatusOr<int> ready = syscalls::poll(fds, timeout);
  // A signal with a handler that runs on this thread (SIGPIPE's, which does
  // nothing: dcfs/termination_signals.h) before anything was ready: nothing
  // was read or served, so
  // nothing is lost, and the loop looks at the session again.
  if (!ready.ok() && StatusToErrno(ready.status()) == EINTR) return false;
  RETURN_IF_ERROR(ready.status()) << "polling /dev/fuse and the extras";
  for (size_t i = 0; i < extras_.size(); ++i) {
    if (fds[i + 1].revents != 0) extras_[i].on_readable();
  }
  if (fds.back().revents != 0) {
    // A termination signal ends the session before any request reported
    // with it is read: none is started once the signal is known.
    TakeTerminationSignals();
    return false;
  }
  return fds[0].revents != 0;
}

void SessionLoop::TakeTerminationSignals() {
  // One read takes one of the pending signals; any other is taken by the
  // next poll's read, or, if Run returns first, delivered to the daemon's
  // handler when Run restores the mask, which sets the flag too. The read
  // follows a POLLIN, so it does not wait; its failure leaves the signal
  // pending, with the same end.
  syscalls::signalfd_read(signals_).IgnoreError();
  // What the handler does (dcfs/termination_signals.h).
  termination_.Set();
}

bool SessionLoop::Ended() const { return termination_.IsSet() || device_gone_; }

void SessionLoop::Begin(uint64_t unique) { serving_.push_back(unique); }

void SessionLoop::End() {
  if (!serving_.empty()) serving_.pop_back();
}

bool SessionLoop::Interrupted() {
  if (serving_.empty()) return false;
  Drain();
  auto it = unanswered_.find(serving_.back());
  return it != unanswered_.end() && it->second;
}

absl::Status SessionLoop::DropAttributes(uint64_t ino) {
  // A negative offset: the attributes alone
  // (fs/fuse/inode.c:fuse_reverse_inval_inode, Linux v7.3-rc7).
  constexpr int64_t kAttributesOnly = -1;
  WireBytes<kFuseInvalInodeSize> notification =
      EncodeInvalInode(ino, kAttributesOnly, /*length=*/0);
  std::array<struct iovec, 1> parts = {
      {{.iov_base = notification.data(), .iov_len = notification.size()}}};
  absl::Status written = sink_.Write(parts);
  // ENOENT: the kernel holds no inode of `ino`, so it caches nothing of it
  // (fs/fuse/inode.c:fuse_reverse_inval_inode's fuse_ilookup, Linux
  // v7.3-rc7): an object a change replaced or removed that the kernel never
  // looked up, or has forgotten. Nothing is left to drop.
  if (!written.ok() && StatusToErrno(written) != ENOENT) return written;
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
  while (!Ended()) {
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
      // 0: ENODEV, the connection gone (libfuse's read returns 0 otherwise
      // only for a session its own INIT refusal exited, after which Run
      // has ended). Run ends once the request being served is answered, as
      // ServeNext's read of ENODEV ends it.
      if (res == 0) device_gone_ = true;
      return;
    }
    auto size = static_cast<size_t>(res);
    absl::StatusOr<DecodedRequest> decoded = Decode(MessageIn(buf, size));
    if (decoded.ok()) {
      if (const auto *interrupt =
              std::get_if<InterruptRequest>(&decoded->body)) {
        MarkInterrupted(interrupt->target);
        std::free(buf.mem);
        continue;
      }
      // In the table from now: an INTERRUPT of it, read by a later drain,
      // marks it before it is served.
      unanswered_.try_emplace(decoded->header.unique, false);
    }
    // Served after the current request (Run), refused there if it is
    // malformed. Its own buffer: the next read allocates another, so
    // nothing overwrites the bytes the request being served points into.
    queued_.push_back({.buf = buf, .size = size});
    return;
  }
}

}  // namespace dcfs
