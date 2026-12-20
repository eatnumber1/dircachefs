// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_SESSION_LOOP_H_
#define DCFS_SESSION_LOOP_H_

#ifndef FUSE_USE_VERSION
#define FUSE_USE_VERSION FUSE_MAKE_VERSION(3, 18)
#endif

// dcfs's FUSE session loop (main.cc), and the daemon's interruption source
// (dcfs/interrupts.h; docs/design.md, "Cancellation").
//
// libfuse's own loop (fuse_session_loop) reads the next message from
// /dev/fuse only once the current request's handler has returned, and the
// kernel queues a request's FUSE_INTERRUPT only after dcfs has read the
// request, so a single-threaded dcfs would never see an interrupt of the
// request it serves. This loop is libfuse's, plus Interrupted(): at an
// interruption point it drains what /dev/fuse already holds without
// blocking. A FUSE_INTERRUPT goes to libfuse at once
// (fuse_session_process_buf: its do_interrupt marks the request it names,
// which fuse_req_interrupted then reports); the first other message ends the
// drain and is served after the current request, before the loop reads
// again (at most one read ahead per interruption point). The kernel delivers
// interrupts ahead of forgets and requests (fuse_dev_do_read), so the drain
// finds a request's own. No thread, no wakeup while idle: draining happens
// only inside a request.

// include-cleaner attributes sigset_t to this header, not <signal.h>.
#include <bits/types/sigset_t.h>

#include <cstdint>
#include <deque>
#include <utility>
#include <vector>

#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "dcfs/fd.h"
#include "dcfs/interrupts.h"
#include "dcfs/kernel_cache.h"
#include "fuse_lowlevel.h"

namespace dcfs {

class SessionLoop final : public Interrupts, public KernelCache {
 public:
  // `se` and `unique_out` are not owned and must outlive this. While
  // libfuse runs a request's handler, `unique_out` holds that request's
  // unique (Context::request_unique), and the value it held before
  // afterwards (0 outside a request).
  SessionLoop(struct fuse_session *se, uint64_t &unique_out);
  ~SessionLoop() override;
  SessionLoop(const SessionLoop &) = delete;
  SessionLoop &operator=(const SessionLoop &) = delete;
  SessionLoop(SessionLoop &&) = delete;
  SessionLoop &operator=(SessionLoop &&) = delete;

  // fuse_session_loop: serves requests until the session exits or the
  // device is gone (OK), or until a refused FUSE_INIT (EPROTO), a failed
  // read of the device (its errno) or a failed end check (its status). The
  // device is made non-blocking first (fcntl's errno), so the loop waits only
  // in poll. SIGHUP, SIGINT and SIGTERM are blocked on this thread while Run
  // runs and read from a signalfd its every poll watches: one ends the loop
  // before any further request is read; a request read ahead is answered
  // first (docs/design.md, "Shutdown"). Other threads must block them
  // (syscalls::pthread_create's do). The mask is restored at return.
  absl::Status Run();

  // Called once, from Run, after the kernel's FUSE_INIT was answered and the
  // session is still going: dcfs is serving. mount.dcfs's wrapper, waiting
  // for that, is told here (dcfs/startup_channel.h).
  void SetOnInit(absl::AnyInvocable<void()> on_init) {
    on_init_ = std::move(on_init);
  }

  // Asked after each message served and after each wait that served a
  // readable extra (AddOnReadable), before the loop serves anything else: a
  // failed status ends Run with it. main.cc's is the failure of the cache's
  // storage its connection holds, which a request's handler,
  // its sync point after the reply, or an extra's callback may leave: the
  // loop serves nothing after it, and the requests still queued (read
  // ahead, or in the kernel) are failed by the connection's end.
  void SetEndCheck(absl::AnyInvocable<absl::Status()> end_check) {
    end_check_ = std::move(end_check);
  }

  // A descriptor to poll beside /dev/fuse while the loop waits for the next
  // request, and what to do when it is readable, between two requests
  // (DirCacheFS::AdoptedCloses and OnAdoptedCloses, F1555; ScanDone and
  // OnScanDone, F1596). `fd` must outlive the loop; an invalid one is not
  // polled. Each readable one is served, in the order added, before the
  // request that arrived with it.
  void AddOnReadable(const FileDescriptor &fd,
                     absl::AnyInvocable<void()> on_readable) {
    extras_.push_back(Extra{.fd = &fd, .on_readable = std::move(on_readable)});
  }

  void Begin(fuse_req *req) override;
  void End() override;
  // Drains /dev/fuse (see the top of this file), then asks libfuse whether
  // the request being served was interrupted.
  bool Interrupted() override;

  // fuse_lowlevel_notify_inval_inode with a negative offset: the attributes
  // only. It takes no lock a request being served holds (fc->killsb shared,
  // fi->lock; no i_rwsem: fs/fuse/notify.c:fuse_notify_inval_inode,
  // fs/fuse/inode.c:fuse_reverse_inval_inode (Linux v7.3-rc7)), so it may be
  // sent from inside the handler of a request on `ino` (docs/design.md,
  // "Ioctls"). An inode the kernel does not hold has nothing cached to drop:
  // OK. Fails with libfuse's errno; from a request's handler, EINVAL from an
  // aborted connection is the one cause.
  absl::Status DropAttributes(uint64_t ino) override;

 private:
  // Serves the next message, a queued one or else one read into `fbuf`:
  // whether the device is still there, or why the loop must stop (a refused
  // FUSE_INIT, a failed read).
  absl::StatusOr<bool> ServeNext(struct fuse_buf &fbuf);
  void Drain();
  // The end check's status, OK without one.
  absl::Status CheckEnd();

  struct fuse_session *se_;
  uint64_t &unique_out_;
  absl::AnyInvocable<void()> on_init_;
  absl::AnyInvocable<absl::Status()> end_check_;
  struct Extra {
    const FileDescriptor *fd = nullptr;
    absl::AnyInvocable<void()> on_readable;
  };
  std::vector<Extra> extras_;
  // Waits until /dev/fuse or a valid one of extras_ is readable, and serves
  // each of those that is (its on_readable): whether /dev/fuse is readable
  // now.
  absl::StatusOr<bool> WaitForRequest();
  // Serves each valid one of extras_ readable now, waiting for none: what Run
  // does before a request read ahead (queued_), which no poll reports.
  absl::Status ServeReadyExtras();
  // Both: a poll(2) of /dev/fuse (if `with_device`), the valid extras and
  // signals_ for up to `timeout`, then each readable extra served: whether
  // /dev/fuse is readable now (false after a signal: a termination signal
  // has exited the session, which Run looks at first).
  absl::StatusOr<bool> PollAndServeExtras(bool with_device,
                                          absl::Duration timeout);
  // Reads the pending termination signals from signals_ and exits the
  // session, as libfuse's handler of them does.
  void TakeTerminationSignals();
  // The calling thread's signal mask before Run blocked the termination
  // signals, which Run restores.
  sigset_t mask_before_run_{};
  // A signalfd of the termination signals, while Run runs.
  FileDescriptor signals_;
  // The requests being served, innermost last (one at a time in the
  // blocking loop; Begin and End pair like a stack).
  std::vector<fuse_req *> serving_;
  // Messages drained at an interruption point, to serve after the current
  // request. Each buffer's memory is libfuse's malloc
  // (fuse_session_receive_buf).
  std::deque<struct fuse_buf> queued_;
};

}  // namespace dcfs

#endif  // DCFS_SESSION_LOOP_H_
