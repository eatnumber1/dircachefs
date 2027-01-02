// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Lent by fusewire: step 7 deletes this file. Build nothing new on it.
#ifndef DCFS_SESSION_LOOP_H_
#define DCFS_SESSION_LOOP_H_

// dcfs's FUSE session loop (main.cc), and the daemon's interruption source
// (dcfs/interrupts.h; docs/design.md, "Cancellation").
//
// The loop reads /dev/fuse itself, through a MessageSource, into buffers of
// its own, decodes every message (//fusewire:fuse_wire), and writes the
// replies through a ReplySink; libfuse sees none
// (docs/plan/notes/own-fuse-protocol-2026-12-19.md, section 5e). It
// answers INIT with its RequestHandler's (FuseDispatch's) choice, hands
// every other request to it, and runs its Destroy on a DESTROY and at the
// session's end (Finish), by libfuse 3.18.2's rule.
//
// The kernel queues a request's FUSE_INTERRUPT only after dcfs has read the
// request, so a single-threaded dcfs that read the next message only once
// the current request's handler has returned would never see an interrupt
// of the request it serves. So at an interruption point (Interrupted()) the
// loop drains what /dev/fuse already holds without blocking. An INTERRUPT
// marks its target in the table of requests read and not answered; the
// first other message ends the drain and is served after the current
// request, before the loop reads again (at most one read ahead per
// interruption point). The kernel delivers interrupts ahead of forgets and
// requests (fuse_dev_do_read), so the drain finds a request's own. No
// thread, no wakeup while idle: draining happens only inside a request.
//
// Every INTERRUPT names a request in the table: the kernel queues one only
// for a request a daemon has read, and takes it back when the request is
// answered (kernel/facts/kernel_facts_fuse_interrupt_test.cc:
// TheInterruptComesAfterItsRequestIsRead, AfterTheReplyNoInterruptIsReadable),
// and this one thread reads, serves and replies. So no INTERRUPT is ever
// answered EAGAIN, as libfuse answered one whose target it had not begun.

// include-cleaner attributes sigset_t to this header, not <signal.h>.
#include <bits/types/sigset_t.h>
// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/fd.h"
#include "bedrock/termination_signals.h"
#include "dcfs/fuse_request.h"
#include "dcfs/interrupts.h"
#include "dcfs/kernel_cache.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/proc_dir.h"

namespace dcfs {

// The ReplySink of the daemon: one writev(2) of the FUSE device per message.
class DeviceReplySink final : public ReplySink {
 public:
  // `device` is not owned and must outlive this.
  explicit DeviceReplySink(const FileDescriptor &device) : device_(device) {}
  absl::Status Write(std::span<const struct iovec> parts) override;

 private:
  const FileDescriptor &device_;
};

// Where the loop's messages come from: /dev/fuse in the daemon
// (DeviceMessageSource); FUSE over io_uring would be a second source
// (docs/plan/notes/own-fuse-protocol-2026-12-19.md, section 2.3).
class MessageSource {
 public:
  MessageSource() = default;
  MessageSource(const MessageSource &) = delete;
  MessageSource &operator=(const MessageSource &) = delete;
  MessageSource(MessageSource &&) = delete;
  MessageSource &operator=(MessageSource &&) = delete;
  virtual ~MessageSource();
  // The descriptor the loop polls: readable while a message is there, or
  // once the connection is gone. The loop makes it non-blocking.
  virtual const FileDescriptor &fd() const = 0;
  // Reads the next message into `buffer`: its size, or the read's errno
  // (EAGAIN: none is there).
  virtual absl::StatusOr<size_t> Read(std::span<char> buffer) = 0;
};

// The daemon's MessageSource: read(2) of the FUSE device.
class DeviceMessageSource final : public MessageSource {
 public:
  // `device` is not owned and must outlive this.
  explicit DeviceMessageSource(const FileDescriptor &device)
      : device_(device) {}
  const FileDescriptor &fd() const override { return device_; }
  absl::StatusOr<size_t> Read(std::span<char> buffer) override;

 private:
  const FileDescriptor &device_;
};

// KernelCache is an interface: its one method with a body is the destructor,
// which is out of line for its vtable's sake (-Wweak-vtables).
// NOLINTNEXTLINE(misc-multiple-inheritance)
class SessionLoop final : public Interrupts, public KernelCache {
 public:
  // The arguments outlive this. While a message is served,
  // `unique_out` holds its unique, and the value it held before afterwards.
  // Requests but INIT, DESTROY and INTERRUPT go to `handler`, which also
  // chooses the INIT reply (Init) and ends the session (Destroy).
  // `termination` is the flag the daemon's termination-signal handlers set, and
  // Run sets it on a signal it reads. `proc` tells of the callers' signals
  // (Killed): with none opened, nothing. It has no default: a server that left
  // it out would not see that Killed always says no.
  SessionLoop(MessageSource &source, uint64_t &unique_out, ReplySink &sink,
              RequestHandler &handler, TerminationFlag &termination,
              const ProcDir &proc);
  ~SessionLoop() override = default;
  SessionLoop(const SessionLoop &) = delete;
  SessionLoop &operator=(const SessionLoop &) = delete;
  SessionLoop(SessionLoop &&) = delete;
  SessionLoop &operator=(SessionLoop &&) = delete;

  // fuse_session_loop: serves requests until a termination signal comes or
  // the device is gone (OK), or until a refused FUSE_INIT (EPROTO), a failed
  // read of the device (its errno) or a failed end check (its status). The
  // device is made non-blocking first (fcntl's errno), so the loop waits only
  // in poll. TerminationFlag::signals (an ignored one is not) are blocked
  // on this thread while Run runs and read from a signalfd its every poll
  // watches: one ends the loop before any further request is read; a
  // request read ahead is answered first (docs/design.md, "Shutdown"). Any
  // other thread must block them (dcfs makes none). The mask is restored.
  absl::Status Run();

  // Serves one message as /dev/fuse delivered it (Run serves each it reads
  // through this): an INIT answered (AnswerInit), a DESTROY to the
  // handler's Destroy (at most once a session) and then answered OK, an
  // INTERRUPT to the table, a message the decoder refuses
  // answered EIO (but one the kernel awaits no reply to) with its ERROR logged
  // once per opcode, any other request to the handler, whose AfterRequest
  // follows unless the session has ended; its unique is in
  // `unique_out` meanwhile. `message` must outlive the call. A message whose
  // header the decoder refuses is answered nothing (ServeMessage's comment
  // says why), with its ERROR logged once per run.
  void ServeMessage(std::span<const char> message);

  // The session's end, after Run (main.cc, once the connection is aborted):
  // the handler's Destroy if an INIT was answered and no DESTROY ran it,
  // libfuse's rule (lib/fuse_lowlevel.c:fuse_session_destroy, libfuse
  // 3.18.2). Later calls do nothing.
  void Finish();

  // Whether a read of the device returned ENODEV or ECONNABORTED: the kernel
  // has aborted the connection, or is about to have, so nothing waits for a
  // reply of this daemon any more. False after a signal ended the loop, or
  // another failure of the read.
  bool DeviceGone() const { return device_gone_; }

  // Called once, from Run, after the kernel's FUSE_INIT was answered and the
  // session is still going: dcfs is serving. mount.dcfs's wrapper, waiting
  // for that, is told here (dcfs/startup_channel.h). A failed status ends Run
  // with it, before another message is served (main.cc's: the wrapper could
  // not be told).
  void SetOnInit(absl::AnyInvocable<absl::Status()> on_init) {
    on_init_ = std::move(on_init);
  }

  // Asked after each message served and after each wait that served a
  // readable extra (AddOnReadable), before the loop serves anything else: a
  // failed status ends Run with it, as a reply that the kernel did not take
  // does (ReplySink::NotTaken). main.cc's is the failure of the cache's
  // storage its connection holds, which a request's handler,
  // its sync point after the reply, or an extra's callback may leave: the
  // loop serves nothing after it, and the requests still queued (read
  // ahead, or in the kernel) are failed by the connection's end.
  void SetEndCheck(absl::AnyInvocable<absl::Status()> end_check) {
    end_check_ = std::move(end_check);
  }

  // A descriptor to poll beside /dev/fuse while the loop waits for the next
  // request, and what to do when it is readable, between two requests
  // (main.cc's: WritebackWatch::Changes, DirCacheFS::DeadConnectionEvents).
  // `fd` must outlive the loop; an invalid one is not
  // polled. Each readable one is served, in the order added, before the
  // request that arrived with it.
  // (One that leaves the daemon work to do says so: WorkIsLeft.)
  void AddOnReadable(const FileDescriptor &fd,
                     absl::AnyInvocable<void()> on_readable) {
    extras_.push_back(Extra{.fd = &fd, .on_readable = std::move(on_readable)});
  }

  // The daemon has work of its own to go on with, as after a request
  // (RequestHandler::AfterRequest): it is asked between requests till it has
  // none.
  void WorkIsLeft() { work_left_ = true; }

  void Begin(uint64_t unique, uint32_t caller) override;
  void End() override;
  // Drains /dev/fuse (see the top of this file), then says whether an
  // INTERRUPT named the request being served.
  bool Interrupted() override;
  bool Killed() override;

  // FUSE_NOTIFY_INVAL_INODE with a negative offset: the attributes only. It
  // takes no lock a request being served holds (fc->killsb shared,
  // fi->lock; no i_rwsem: fs/fuse/notify.c:fuse_notify_inval_inode,
  // fs/fuse/inode.c:fuse_reverse_inval_inode (Linux v7.3-rc7)), so it may be
  // sent from a handler of a request on `ino`. An inode the kernel does not
  // hold: OK. Fails with the write's errno: EINVAL of an aborted connection,
  // from Linux 7.2 on, or ENOMEM, which also ends Run (NotTaken).
  // Pinned: FuseInvalInodeFactsTest.ItIsTakenWhileARequestOnTheInodeIsServed
  // Pinned: FuseInvalInodeFactsTest.AnInodeNotHeldIsEnoent
  // Pinned: FusectlFactsTest.AnAbortedConnectionTakesNoReplyAndReadsEnodev
  absl::Status DropAttributes(uint64_t ino) override;

 private:
  // Serves the next message, a queued one or else one read into buffer_, if
  // the device is still there: fails if the loop must stop (a refused
  // FUSE_INIT, a failed or short read).
  absl::Status ServeNext();
  // Run's OK end: a failed RET_CHECK if a request read is left unanswered
  // in the table, which the table's invariant rules out.
  absl::Status NothingLeftUnanswered() const;
  // The one place a message from the device is decoded (ServeMessage's, and
  // the drain's look for an INTERRUPT): the whole message, contiguous, in;
  // the request or the refusal out. Elsewhere only the header is read
  // (DecodeRequestHeader: fixed offsets).
  absl::StatusOr<DecodedRequest> Decode(std::span<const char> message) const;
  void Drain();
  // If the handler asks for it (RequestHandler::ForgetsFirst), reads the device
  // until it is empty before `message` is served, and serves each FORGET that
  // is there; the requests are served after `message`, in their order.
  void ServeForgetsBefore(std::span<const char> message);
  // Takes in `message`, read ahead: an INTERRUPT marks its request, and that is
  // all; any other awaits its serving from here on. Whether it was one.
  bool TakeInterrupt(std::span<const char> message);
  // One read of the device into drain_buffer_ for Drain: the message, or
  // none when the read fails (the drain then ends; ENODEV and ECONNABORTED
  // also mark the device gone).
  std::optional<std::span<const char>> ReadToDrain();
  // The end check's status, OK without one; else what was not taken.
  absl::Status CheckEnd();
  // Marks the request an INTERRUPT names (`target`), if it is in the table.
  void MarkInterrupted(uint64_t target);
  // Answers a message whose body the decoder refused (`refusal`) EIO, if
  // the kernel awaits a reply to it, and logs the refusal at ERROR once per
  // opcode.
  void Refuse(const RequestHeader &header, const absl::Status &refusal);
  // Answers the INIT `offer` of request `unique` with the handler's choice,
  // the session then initialized; or, the version refused (major 7, minor
  // kMinimumProtocolMinor or later: init_choice.h), the handler's
  // refusal or a choice the read buffers cannot hold, why, the session left
  // awaiting an INIT, which ServeMessage answers EPROTO.
  absl::Status AnswerInit(uint64_t unique, const InitOffer &offer);
  // Writes the error reply `error` to request `unique`.
  void AnswerError(uint64_t unique, ReplyError error);
  // Writes the whole message `parts` (a reply), logging a failed write
  // (ReplySink::NotTaken has what follows from it).
  void WriteReply(uint64_t unique, std::span<const struct iovec> parts);

  MessageSource &source_;
  uint64_t &unique_out_;
  ReplySink &sink_;
  RequestHandler &handler_;
  TerminationFlag &termination_;
  // Whether a read found the device gone (ENODEV, ECONNABORTED): DeviceGone.
  bool device_gone_ = false;
  // What the decoder accepts next: INIT until one is answered, and again
  // after a DESTROY (libfuse's got_init: lib/fuse_lowlevel.c:
  // fuse_req_opcode_sanity_ok, libfuse 3.18.2).
  SessionState state_ = SessionState::kAwaitingInit;
  // Whether the handler's Destroy has run (a DESTROY's or Finish's):
  // libfuse's got_destroy, which nothing clears. Destroy runs at most once.
  bool destroyed_ = false;
  // The next piece of the handler's own work, if any is left, while no request
  // waits; then the end check.
  absl::Status GoOnWithWork();
  // Whether the handler's AfterRequest has more to do.
  bool work_left_ = false;
  absl::AnyInvocable<absl::Status()> on_init_;
  absl::AnyInvocable<absl::Status()> end_check_;
  struct Extra {
    const FileDescriptor *fd = nullptr;
    absl::AnyInvocable<void()> on_readable;
  };
  std::vector<Extra> extras_;
  // Waits (or only looks, with work_left_) until /dev/fuse or a valid one of
  // extras_ is readable, and serves
  // each of those that is (its on_readable): whether /dev/fuse is readable
  // now.
  absl::StatusOr<bool> WaitForRequest();
  // Serves each valid one of extras_ readable now, waiting for none: what Run
  // does before a request read ahead (queued_), which no poll reports.
  absl::Status ServeReadyExtras();
  // Both: a poll(2) of /dev/fuse, the extras (it ignores an invalid one) and
  // signals_ for up to `timeout`, then each readable extra served: whether
  // /dev/fuse is readable now (false after a signal: a termination signal
  // has ended the session, which Run looks at first).
  absl::StatusOr<bool> PollAndServeExtras(absl::Duration timeout);
  // Reads the pending termination signals from signals_ and sets the
  // termination flag, as the handler of them does.
  void TakeTerminationSignals();
  // Whether the session has ended: a termination signal came, or a drain
  // found the device gone. Run then serves what it read ahead and stops.
  bool Ended() const;
  // The signals Run blocks and reads from signals_: those whose handler
  // sets the termination flag (TerminationFlag::signals), never an ignored
  // one, which blocked would no longer be ignored.
  const sigset_t &TeardownSignals() const { return termination_.signals(); }
  // The calling thread's signal mask before Run blocked the termination
  // signals, which Run restores.
  sigset_t mask_before_run_{};
  // A signalfd of the termination signals, while Run runs.
  FileDescriptor signals_;
  // The requests read and not answered, by unique: the ones being served
  // and the ones read ahead (queued_). Whether an INTERRUPT named each.
  // Every message ServeMessage serves leaves it.
  absl::flat_hash_map<uint64_t, bool> unanswered_;
  // The requests being served, innermost last (one at a time in the blocking
  // loop; Begin and End pair like a stack).
  struct Served {
    uint64_t unique;
    uint32_t caller;
  };
  std::vector<Served> serving_;
  const ProcDir &proc_;
  // The buffers the loop's reads fill: ReadBufferSize's bytes each
  // (fusewire/init_choice.h), so every request the kernel may send after
  // the INIT reply fits (AnswerInit refuses a choice they cannot hold).
  // Invariant: a message being served points into
  // buffer_ (ServeNext's read) or into a string of queued_ (moved out to
  // serve it), never into drain_buffer_, so a drain, which reads into
  // drain_buffer_ alone, never overwrites the bytes of a request being
  // served; and ServeNext reads into buffer_ only between serves.
  // Not an absl::FixedArray, whose destructor visits each element in an
  // unoptimized build: a second of a guest's time for these two.
  std::unique_ptr<char[]> buffer_storage_;
  std::unique_ptr<char[]> drain_buffer_storage_;
  std::span<char> buffer_;
  std::span<char> drain_buffer_;
  // Messages drained at an interruption point, to serve after the current
  // request: copies of exactly their bytes.
  std::deque<std::string> queued_;
  // The opcodes whose refusal was logged (Refuse), and whether an INTERRUPT
  // of no request was (MarkInterrupted): once per run each.
  absl::flat_hash_set<uint32_t> refusals_logged_;
  bool stray_interrupt_logged_ = false;
  // Whether a message without a header was (ServeMessage): once per run.
  bool header_refusal_logged_ = false;
};

}  // namespace dcfs

#endif  // DCFS_SESSION_LOOP_H_
