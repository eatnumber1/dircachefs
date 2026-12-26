// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "fusewire/session_loop.h"

// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <fcntl.h>
#include <linux/fuse.h>
#include <poll.h>
// The SIG* names: include-cleaner looks for them in <signal.h>, not
// <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the declarations' header.
#include <signal.h>
#include <sys/poll.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>

#include "absl/algorithm/container.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/inlined_vector.h"
#include "absl/functional/overload.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "bedrock/fd.h"
#include "bedrock/ret_check.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "dcfs/backing.h"
#include "fusewire/fuse_init_policy.h"
#include "fusewire/fuse_request.h"
#include "fusewire/fuse_wire.h"

namespace dcfs {
namespace {

// F1583: a request a poll saw leaves /dev/fuse if its caller is killed first
// (fs/fuse/dev.c:fuse_remove_pending_req, Linux v7.3-rc7), and a blocking
// read then sleeps until the next message (fuse_dev_do_read): in a drain, with
// the request being served unanswered. libfuse opens the device blocking
// (3.18.2 lib/mount.c:fuse_mount_sys); non-blocking, the read fails with
// EAGAIN instead. Every wait for a message is then WaitForRequest's poll.
// Pinned: FuseDeviceFactsTest.AKilledCallersUnreadRequestLeavesTheDevice
absl::Status SetNonBlocking(const FileDescriptor &device) {
  ASSIGN_OR_RETURN(int flags, syscalls::fcntl<F_GETFL>(device));
  return syscalls::fcntl<F_SETFL>(device, flags | O_NONBLOCK);
}

// Whether a failed read of the device, of errno `errnum`, says that the
// connection is gone: aborted by an unmount or through fusectl
// (fs/fuse/dev.c:fuse_dev_do_read, Linux v6.12, v6.18 and v7.3-rc7). ENODEV
// once the abort is done; ECONNABORTED to a server granted FUSE_ABORT_ERROR,
// as dcfs is not, and to any server whose read took a request while the abort
// was under way.
// Pinned: FusectlFactsTest.TheProbeWaitsForAPlainUnmountsTeardown
// Pinned: FusectlFactsTest.AnAbortedConnectionTakesNoReplyAndReadsEnodev
// Read, not pinned: the read during the abort (no test can hold the kernel
// there)
bool SaysConnectionGone(int errnum) {
  return errnum == ENODEV || errnum == ECONNABORTED;
}

// `fd` to poll if it is set and valid (AddOnReadable), else none: poll then
// ignores the entry.
// chosen: room for /dev/fuse, main.cc's four extras and the termination
// signals without a heap allocation.
constexpr size_t kInlinePolled = 6;

absl::optional_ref<const FileDescriptor> Pollable(const FileDescriptor *fd) {
  if (fd == nullptr || !fd->valid()) return std::nullopt;
  return *fd;
}

// A read of `n` bytes: a message, or no message of the kernel's when it is
// shorter than a header (the kernel hands out whole messages:
// fs/fuse/dev.c:fuse_dev_do_read, Linux v7.3-rc7), which libfuse's read
// refused with EIO (3.18.2 _fuse_session_receive_buf).
// Pinned: KernelFactsFuseRequestsTest.TheRequestsOfAFileAreDecodedAsSent
absl::Status CheckWhole(size_t n) {
  if (n >= kFuseInHeaderSize) return absl::OkStatus();
  return ProducedErrnoToStatus(
      EIO, absl::StrCat("a read of /dev/fuse of ", n,
                        " bytes, shorter than a request's header"));
}

bool IsForget(const std::string &message) {
  absl::StatusOr<RequestHeader> header = DecodeRequestHeader(message);
  return header.ok() &&
         (header->opcode == FUSE_FORGET || header->opcode == FUSE_BATCH_FORGET);
}

}  // namespace

absl::Status DeviceReplySink::Write(std::span<const struct iovec> parts) {
  // Whole or not at all, as libfuse 3.18.2 relied on too
  // (lib/fuse_lowlevel.c:fuse_write_msg_dev).
  return WriteFuseDevice(device_, parts);
}

// Out of line, so that the vtable is emitted here alone (-Wweak-vtables).
MessageSource::~MessageSource() = default;

absl::StatusOr<size_t> DeviceMessageSource::Read(std::span<char> buffer) {
  return ReadFuseDevice(device_, buffer);
}

SessionLoop::SessionLoop(MessageSource &source, uint64_t &unique_out,
                         ReplySink &sink, RequestHandler &handler,
                         TerminationFlag &termination)
    : source_(source),
      unique_out_(unique_out),
      sink_(sink),
      handler_(handler),
      termination_(termination) {
  size_t size = ReadBufferSize(syscalls::page_size());
  // Not zeroed: a read fills what is served, and pages never read into
  // are never touched.
  buffer_storage_ = std::make_unique_for_overwrite<char[]>(size);
  drain_buffer_storage_ = std::make_unique_for_overwrite<char[]>(size);
  buffer_ = SpanOf(buffer_storage_.get(), size);
  drain_buffer_ = SpanOf(drain_buffer_storage_.get(), size);
}

absl::Status SessionLoop::Run() {
  // Blocked here (dcfs makes no other thread; a sanitizer runtime's blocks
  // them), the signals whose handler sets the flag stay pending until the
  // loop reads them from signals_, which its every poll watches: none is
  // spent between the look at Ended and the wait, or waits behind requests.
  // One delivered before has set the flag, which the first look sees. An
  // ignored one is not among them: blocked it would no longer be ignored
  // (kernel/signal.c:sig_ignored, Linux v7.3-rc7).
  // pthread_sigmask(3) fails only with EINVAL, for an invalid `how`.
  ASSIGN_OR_RETURN(mask_before_run_,
                   syscalls::pthread_sigmask_old(SIG_BLOCK, TeardownSignals()));
  // A signal still pending (one that came after the last poll) is delivered
  // here to the daemon's handler, which sets the flag again.
  absl::Cleanup restore_mask = [this] {
    LogIfFailed(syscalls::pthread_sigmask(SIG_SETMASK, mask_before_run_),
                "the termination signals stay blocked in this thread");
  };
  // EMFILE, ENFILE, ENOMEM (signalfd(2)): the loop cannot learn of a signal.
  ASSIGN_OR_RETURN(signals_, syscalls::signalfd(TeardownSignals()),
                   _ << "watching for the termination signals");
  absl::Cleanup close_signals = [this] { signals_ = FileDescriptor(); };
  RETURN_IF_ERROR(SetNonBlocking(source_.fd()));
  while (true) {
    // A request read ahead has left the kernel: it is answered even after
    // the session has ended, or its caller would get no reply.
    if (Ended() && queued_.empty()) {
      return NothingLeftUnanswered();
    }
    if (queued_.empty()) {
      ASSIGN_OR_RETURN(bool request_ready, WaitForRequest());
      RETURN_IF_ERROR(CheckEnd());
      if (!request_ready) {
        RETURN_IF_ERROR(GoOnWithWork());
        continue;
      }
    } else {
      // A request read ahead waits for no poll; an extra readable now is
      // served before it all the same, as before one the poll would report
      // (a change of the kernel's writeback settings is read before the
      // request is decided on).
      RETURN_IF_ERROR(ServeReadyExtras());
      RETURN_IF_ERROR(CheckEnd());
    }
    ASSIGN_OR_RETURN(bool device_open, ServeNext());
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

absl::StatusOr<bool> SessionLoop::ServeNext() {
  if (!queued_.empty()) {
    std::string next = std::move(queued_.front());
    queued_.pop_front();
    ServeForgetsBefore(next);
    ServeMessage(next);
    return true;
  }
  absl::StatusOr<size_t> read = source_.Read(buffer_);
  if (!read.ok()) {
    int errnum = StatusToErrno(read.status());
    // As libfuse took ENODEV.
    if (SaysConnectionGone(errnum)) {
      device_gone_ = true;
      return false;
    }
    switch (errnum) {
      // What the poll saw readable was taken back (SetNonBlocking): Run
      // polls again, which waits for the next message.
      case EAGAIN:
        return true;
      // Any other ends the loop with it. None is known: no read of the
      // device returns ENOENT, which libfuse read again, nor EINTR: the one
      // wait a signal interrupts is the wait for a request, and with O_NONBLOCK
      // fuse_dev_do_read returns EAGAIN before it (fs/fuse/dev.c, Linux v6.12
      // and v7.3). The device is non-blocking whoever opened it (libfuse's
      // mount, dcfs's from slice f): Run sets O_NONBLOCK before its first read
      // (SetNonBlocking, pinned by
      // SessionLoopDrainTest.ReadsTheDeviceNonBlocking), and the daemon
      // reads it only inside Run (a drain runs inside a request Run serves).
      default:
        return read.status();
    }
  }
  RETURN_IF_ERROR(CheckWhole(*read));
  std::span<const char> message = std::span(buffer_).first(*read);
  absl::StatusOr<RequestHeader> header = DecodeRequestHeader(message);
  ServeForgetsBefore(message);
  ServeMessage(message);
  if (!header.ok() || header->opcode != FUSE_INIT) return true;
  // An INIT that left the session awaiting one ends it with EPROTO, as
  // libfuse's loop ended on its refusal (its do_init's se->error): one
  // AnswerInit refused, or one the decoder refused and Refuse answered
  // EIO. Nothing more is read, and
  // mount.dcfs's wrapper is never told that dcfs is serving. An INIT the
  // decoder refuses after an answered one (state_ stays kInitialized) ends
  // nothing: on_init_ has run already.
  if (state_ != SessionState::kInitialized) {
    return ProducedErrnoToStatus(EPROTO, "The kernel's FUSE_INIT was refused");
  }
  if (on_init_) RETURN_IF_ERROR(std::exchange(on_init_, nullptr)());
  return true;
}

void SessionLoop::ServeMessage(std::span<const char> message) {
  absl::StatusOr<RequestHeader> header = DecodeRequestHeader(message);
  if (!header.ok()) {
    // No request to answer: the loop's read refuses a message shorter than
    // a header (CheckWhole), and the kernel's len is the message's
    // (fs/fuse/dev.c:fuse_copy_args, Linux v7.3-rc7), so a message whose
    // len is not is none the kernel framed, and its unique names no request
    // it waits on.
    // Pinned: KernelFactsFuseRequestsTest.TheRequestsOfAFileAreDecodedAsSent
    if (!std::exchange(header_refusal_logged_, true)) {
      LOG(ERROR) << header.status() << " (said once)";
    }
    return;
  }
  // The handler reads the request's unique from `unique_out`, the same the
  // header gives FuseRequest; a message served inside another's handler
  // (none in the daemon: a drain serves only INTERRUPTs, which run no
  // handler) restores its value. And whatever the message is, it is
  // answered (by the handler, Refuse or this loop) or awaits no answer once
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
  std::visit(
      absl::Overload{
          [&](const InitRequest &init) {
            // A refused INIT ends the session (ServeNext);
            // main.cc's LastErrorSink reports why.
            if (absl::Status answered = AnswerInit(header->unique, init.offer);
                !answered.ok()) {
              LOG(ERROR) << answered;
              AnswerError(header->unique, ReplyError::Of<EPROTO>());
            }
          },
          [&](const DestroyRequest &) {
            // Destroy, then the reply: libfuse's order
            // (_do_destroy). A DESTROY after an INIT
            // after a DESTROY, which no kernel sends
            // (each connection's DESTROY is its last
            // message: fs/fuse/inode.c:fuse_conn_destroy,
            // Linux v7.3-rc7), runs none again.
            if (!std::exchange(destroyed_, true)) {
              handler_.Destroy();
            }
            state_ = SessionState::kAwaitingInit;
            work_left_ = false;
            WireBytes<kFuseOutHeaderSize> reply =
                EncodeReplyHeader(header->unique, 0);
            std::array<struct iovec, 1> parts = {
                {{.iov_base = reply.data(), .iov_len = reply.size()}}};
            WriteReply(header->unique, parts);
          },
          [&](const InterruptRequest &interrupt) {
            MarkInterrupted(interrupt.target);
          },
          [&](const auto &) {
            unanswered_.try_emplace(header->unique, false);
            handler_.Serve(*decoded, sink_);
            // Not once the session has ended: a stop waits for no disk
            // (docs/design.md, "Shutdown").
            work_left_ = !Ended() && handler_.AfterRequest();
          }},
      decoded->body);
}

absl::Status SessionLoop::AnswerInit(uint64_t unique, const InitOffer &offer) {
  // Protocol 7 is the only major (include/uapi/linux/fuse.h:
  // FUSE_KERNEL_VERSION, Linux v7.3-rc7); libfuse refused a lower one and
  // answered a higher one with its own version for a second INIT, which no
  // kernel dcfs serves sends. Below 7.41 is a kernel older than the minimum
  // russ ruled (fuse_init_policy.h: kMinimumProtocolMinor).
  if (offer.major != kFuseProtocolMajor ||
      offer.minor < kMinimumProtocolMinor) {
    return FailedPreconditionErrorBuilder()
           << "The kernel's FUSE protocol is " << offer.major << "."
           << offer.minor << "; dcfs serves " << kFuseProtocolMajor << "."
           << kMinimumProtocolMinor
           << " (Linux 6.12) and later; refusing to mount";
  }
  ASSIGN_OR_RETURN(InitChoice choice, handler_.Init(offer));
  // Every request the reply lets the kernel send must fit the read buffers
  // (fs/fuse/dev.c:fuse_dev_do_read: a read smaller than the header, a
  // WRITE's header and max_write fails with EINVAL, Linux v7.3-rc7).
  RET_CHECK(buffer_.size() >=
            kFuseInHeaderSize + kFuseWriteInSize + choice.limits.max_write)
      << "max_write " << choice.limits.max_write << " exceeds the "
      << buffer_.size() << "-byte read buffers";
  // Before the reply, as libfuse sets got_init (_do_init): the kernel may
  // send the next request as soon as it has it.
  state_ = SessionState::kInitialized;
  WireBytes<kFuseInitOutSize> body = EncodeInit(choice.grants, choice.limits);
  WireBytes<kFuseOutHeaderSize> reply_header =
      EncodeReplyHeader(unique, static_cast<uint32_t>(body.size()));
  std::array<struct iovec, 2> parts = {
      {{.iov_base = reply_header.data(), .iov_len = reply_header.size()},
       {.iov_base = body.data(), .iov_len = body.size()}}};
  WriteReply(unique, parts);
  return absl::OkStatus();
}

void SessionLoop::Finish() {
  // state_ is kInitialized after an INIT AnswerInit answered, until a
  // DESTROY (ServeMessage): libfuse's got_init.
  if (state_ == SessionState::kInitialized &&
      !std::exchange(destroyed_, true)) {
    handler_.Destroy();
  }
}

absl::StatusOr<DecodedRequest> SessionLoop::Decode(
    std::span<const char> message) const {
  return DecodeDeviceMessage(message, state_);
}

void SessionLoop::AnswerError(uint64_t unique, ReplyError error) {
  WireBytes<kFuseOutHeaderSize> reply = EncodeErrorReply(unique, error);
  std::array<struct iovec, 1> parts = {
      {{.iov_base = reply.data(), .iov_len = reply.size()}}};
  WriteReply(unique, parts);
}

void SessionLoop::WriteReply(uint64_t unique,
                             std::span<const struct iovec> parts) {
  // A failed write leaves the request unanswered, which no retry changes:
  // the kernel refused the reply (fs/fuse/dev.c:fuse_dev_do_write).
  absl::Status written = sink_.Write(parts);
  LOG_IF(WARNING, !written.ok())
      << "answering request " << unique << ": " << written;
}

void SessionLoop::Refuse(const RequestHeader &header,
                         const absl::Status &refusal) {
  // No correct kernel sends what the decoder refuses (fusewire/fuse_wire.h,
  // DecodeDeviceMessage): one kind from a faulty one would come again and
  // again, so once per opcode.
  if (refusals_logged_.insert(header.opcode).second) {
    LOG(ERROR) << refusal << " (said once for this opcode)";
  }
  if (!AwaitsReply(header.opcode)) return;
  AnswerError(header.unique, ReplyError::Of<EIO>());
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

absl::Status SessionLoop::GoOnWithWork() {
  if (!work_left_ || Ended()) return absl::OkStatus();
  work_left_ = handler_.AfterRequest();
  return CheckEnd();
}

absl::StatusOr<bool> SessionLoop::WaitForRequest() {
  // The only wait for a message: the device is non-blocking (SetNonBlocking).
  return PollAndServeExtras(
      /*with_device=*/true,
      work_left_ ? absl::ZeroDuration() : absl::InfiniteDuration());
}

absl::Status SessionLoop::ServeReadyExtras() {
  return PollAndServeExtras(/*with_device=*/false, absl::ZeroDuration())
      .status();
}

absl::StatusOr<bool> SessionLoop::PollAndServeExtras(bool with_device,
                                                     absl::Duration timeout) {
  // /dev/fuse first (an entry with no descriptor, ignored, without it),
  // then the extras.
  absl::InlinedVector<syscalls::PollEntry, kInlinePolled> fds = {
      {.fd = with_device
                 ? absl::optional_ref<const FileDescriptor>(source_.fd())
                 : std::nullopt,
       .events = POLLIN}};
  for (const Extra &extra : extras_) {
    fds.push_back({.fd = Pollable(extra.fd), .events = POLLIN});
  }
  // The termination signals, last (Run).
  fds.push_back({.fd = Pollable(&signals_), .events = POLLIN});
  absl::StatusOr<int> ready = syscalls::poll(fds, timeout);
  // A signal with a handler that runs on this thread (SIGPIPE's, which does
  // nothing: bedrock/termination_signals.h) before anything was ready: nothing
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
  // follows a POLLIN, so it does not wait; its failure is logged and leaves
  // the signal pending, with the same end.
  LogIfFailed(syscalls::signalfd_read(signals_),
              "the termination signal stays pending until Run ends");
  // What the handler does (bedrock/termination_signals.h).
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
  // Pinned: FuseInvalInodeFactsTest.ANegativeOffsetDropsTheAttributesAlone
  constexpr int64_t kAttributesOnly = -1;
  WireBytes<kFuseInvalInodeSize> notification =
      EncodeInvalInode(ino, kAttributesOnly, /*length=*/0);
  std::array<struct iovec, 1> parts = {
      {{.iov_base = notification.data(), .iov_len = notification.size()}}};
  // ENOENT: the kernel holds no inode of `ino`, so it caches nothing of it
  // (fs/fuse/inode.c:fuse_reverse_inval_inode's fuse_ilookup, Linux
  // v7.3-rc7): an object a change replaced or removed that the kernel never
  // looked up, or has forgotten. Nothing is left to drop.
  // Pinned: FuseInvalInodeFactsTest.AnInodeNotHeldIsEnoent
  if (absl::Status written = sink_.Write(parts);
      !written.ok() && StatusToErrno(written) != ENOENT) {
    return written;
  }
  return absl::OkStatus();
}

void SessionLoop::Drain() {
  // The kernel hands out interrupts before forgets and requests
  // (fuse_dev_do_read), so the drain stops at the first other message: at
  // most one request is read ahead per interruption point, and the rest stay
  // queued in the kernel, where an interrupt or a killed caller can still
  // take them back.
  while (!Ended()) {
    // The poll spares the read when nothing is there. It promises nothing:
    // what it saw can be taken back before the read, which on the
    // non-blocking device (SetNonBlocking) then fails with EAGAIN.
    absl::StatusOr<short> ready = syscalls::poll(source_.fd(), POLLIN, 0);
    if (!ready.ok()) {
      LOG(WARNING) << "checkpoint: " << ready.status();
      return;
    }
    if ((*ready & POLLIN) == 0) return;
    std::optional<std::span<const char>> message = ReadToDrain();
    if (!message.has_value()) return;
    if (TakeInterrupt(*message)) continue;
    // Served after the current request (Run), refused there if it is
    // malformed: a copy of its bytes, since the next drain reuses
    // drain_buffer_.
    queued_.emplace_back(message->begin(), message->end());
    return;
  }
}

bool SessionLoop::TakeInterrupt(std::span<const char> message) {
  absl::StatusOr<DecodedRequest> decoded = Decode(message);
  // Its serving refuses one that is malformed.
  if (decoded.ok()) {
    if (const auto *interrupt = std::get_if<InterruptRequest>(&decoded->body)) {
      MarkInterrupted(interrupt->target);
      return true;
    }
    // In the table from now: an INTERRUPT of it, read by a later drain, marks
    // it before it is served.
    unanswered_.try_emplace(decoded->header.unique, false);
  }
  return false;
}

void SessionLoop::ServeForgetsBefore(std::span<const char> message) {
  // An INTERRUPT of `message` itself may be there too.
  if (state_ != SessionState::kInitialized || !handler_.ForgetsFirst() ||
      TakeInterrupt(message)) {
    return;
  }
  // What the device has comes after what was read ahead, and the serving of a
  // FORGET may read ahead too.
  while (std::optional<std::span<const char>> next = ReadToDrain()) {
    if (!TakeInterrupt(*next)) queued_.emplace_back(next->begin(), next->end());
  }
  while (true) {
    auto forget = absl::c_find_if(queued_, IsForget);
    if (forget == queued_.end()) return;
    std::string taken = std::move(*forget);
    queued_.erase(forget);
    ServeMessage(taken);
  }
}

std::optional<std::span<const char>> SessionLoop::ReadToDrain() {
  // drain_buffer_, never buffer_, which the request being served may point
  // into (the header's invariant).
  absl::StatusOr<size_t> read = source_.Read(drain_buffer_);
  if (!read.ok()) {
    // The connection gone: Run ends once the request being served is
    // answered, as its own read of the same errno ends it. Any other failure
    // (EAGAIN: taken back) ends the drain alone, and Run's next read
    // decides, as libfuse's drain did.
    if (SaysConnectionGone(StatusToErrno(read.status()))) device_gone_ = true;
    return std::nullopt;
  }
  // A read shorter than a header ends the drain alone too, as libfuse's EIO
  // did (CheckWhole says why none comes).
  if (!CheckWhole(*read).ok()) return std::nullopt;
  return std::span(drain_buffer_).first(*read);
}

}  // namespace dcfs
