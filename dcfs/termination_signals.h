// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TERMINATION_SIGNALS_H_
#define DCFS_TERMINATION_SIGNALS_H_

// The daemon's handlers of the signals that end it (docs/design.md,
// "Shutdown"), in place of libfuse's (3.18.2 lib/fuse_signals.c,
// fuse_set_signal_handlers and fuse_remove_signal_handlers), with the same
// rules:
//
// - SIGHUP, SIGINT and SIGTERM set a TerminationFlag, which the session loop
//   looks at (dcfs/session_loop.h). While the loop runs they are blocked on
//   its thread and read from a signalfd instead; the handlers serve the time
//   before (a signal ends the start's wait for an earlier daemon's lock:
//   umount_helper.cc's LockOldFile, whose flock then fails with EINTR) and
//   after (a signal pending when the loop restores the mask).
// - SIGPIPE gets a handler that does nothing, not SIG_IGN: a SIGPIPE then
//   ends a wait with EINTR (session_loop_test's
//   AnotherSignalsEintrEndsOnlyTheWait) instead of killing the daemon, which
//   writes to the startup channel and the device.
// - No SA_RESTART: a restartable syscall a handler interrupts (flock, a read)
//   fails with EINTR rather than going on (signal(7)), which is how a signal
//   ends the lock wait.
// - A signal whose action is SIG_IGN keeps it (see Install).

// include-cleaner attributes sigset_t to this header, not <signal.h>.
#include <bits/types/sigset_t.h>

#include <atomic>
#include <vector>

namespace dcfs {

// Whether a termination signal has come, and which signals' handlers set
// it. Set from a signal handler, so `set_` is a lock-free atomic
// (async-signal-safe: signal-safety(7)).
class TerminationFlag {
 public:
  bool IsSet() const { return set_.load(std::memory_order_relaxed); }
  void Set() { set_.store(true, std::memory_order_relaxed); }
  // The termination signals whose handler sets this flag while the
  // TerminationSignals that installed it lives: those SessionLoop::Run
  // blocks and reads from its signalfd. Empty otherwise.
  const sigset_t &signals() const { return signals_; }

 private:
  friend class TerminationSignals;

  static_assert(std::atomic<bool>::is_always_lock_free);
  std::atomic<bool> set_{false};
  // Value-initialized: no bit set, so no member
  // (TheFlagNamesTheSignalsWhoseHandlerSetsIt reads it empty).
  sigset_t signals_{};
};

// The installed handlers, while it lives; its end puts SIG_DFL back on each
// signal it gave a handler. The handlers are the process's, so at most one
// lives at a time (the daemon makes one, RunDaemon's).
class TerminationSignals {
 public:
  // Gives SIGHUP, SIGINT and SIGTERM the handler that sets `flag`, and
  // SIGPIPE one that does nothing, each unless its action is SIG_IGN: an
  // ignore the daemon inherited through execve (Linux v7.3-rc7
  // kernel/signal.c:flush_signal_handlers keeps SIG_IGN and resets every
  // handler to SIG_DFL), as nohup(1) ignores SIGHUP and a non-interactive
  // shell's `cmd &` ignores SIGINT, is the caller's choice, kept as libfuse
  // keeps it. No other action can be there: nothing in dcfs installs a handler
  // before this. `flag` must outlive the handlers. Cannot fail: sigaction(2)
  // fails only for an invalid signal or a bad pointer (EINVAL, EFAULT),
  // which these four and syscalls' own structures are not.
  static TerminationSignals Install(TerminationFlag &flag);

  TerminationSignals(TerminationSignals &&other) noexcept;
  TerminationSignals &operator=(TerminationSignals &&) = delete;
  TerminationSignals(const TerminationSignals &) = delete;
  TerminationSignals &operator=(const TerminationSignals &) = delete;
  ~TerminationSignals();

 private:
  explicit TerminationSignals(TerminationFlag &flag) : flag_(&flag) {}

  // Null once moved from.
  TerminationFlag *flag_;
  // The signals given a handler, for the end to put SIG_DFL back.
  std::vector<int> installed_;
};

}  // namespace dcfs

#endif  // DCFS_TERMINATION_SIGNALS_H_
