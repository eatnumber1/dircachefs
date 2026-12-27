// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef BEDROCK_TERMINATION_SIGNALS_H_
#define BEDROCK_TERMINATION_SIGNALS_H_

// The daemon's handlers of the signals that end it (docs/design.md,
// "Shutdown"), in place of libfuse's (3.18.2 lib/fuse_signals.c,
// fuse_set_signal_handlers and fuse_remove_signal_handlers), with the same
// rules:
//
// - SIGHUP, SIGINT and SIGTERM set a TerminationFlag, which the session loop
//   looks at (fusewire/session_loop.h). While the loop runs, those given a
//   handler (TerminationFlag::signals) are blocked on its thread and read
//   from a signalfd instead; the handlers serve the time before (a signal
//   ends the start's wait for an earlier daemon's lock: umount_helper.cc's
//   LockOldFile, whose flock then fails with EINTR) and the instant after
//   the loop (a signal pending when the loop restores the mask runs the
//   handler once). RunDaemon then blocks them again to the process's exit
//   (dcfs/main.cc, row F3201): a signal in the shutdown interrupts no call
//   of it and cannot end dcfs before it marks the shutdown clean.
// - SIGPIPE gets a handler that does nothing, not SIG_IGN: a SIGPIPE then
//   ends a wait with EINTR (session_loop_test's
//   AnotherSignalsEintrEndsOnlyTheWait) instead of killing the daemon, which
//   writes to the startup channel and the device.
// - No SA_RESTART: a restartable syscall a handler interrupts (flock, a read)
//   fails with EINTR rather than going on (signal(7)), which is how a signal
//   ends the lock wait.
// - A signal whose action is SIG_IGN keeps it for the whole run (see
//   Install): the loop does not block it either, since the kernel never
//   ignores a blocked signal (kernel/signal.c:sig_ignored, Linux v7.3-rc7).
// Pinned: IgnoredSignalFactsTest.ABlockedOneIsKeptThoughIgnored

// include-cleaner attributes sigset_t to this header, not <signal.h>.
#include <bits/types/sigset_t.h>

#include <atomic>
#include <cstddef>

#include "absl/base/nullability.h"
#include "absl/container/inlined_vector.h"

namespace bedrock {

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
// signal it gave a handler. The handlers are the process's, so one
// installation at a time holds them: Install while one lives installs
// nothing and leaves its `flag` unset with no signals, the living one's
// handlers setting its own flag (the daemon makes one, RunDaemon's).
// Install does not fail: sigaction(2) fails only for an invalid signal or a
// bad pointer (EINVAL, EFAULT), which these and syscalls' structures are not.
// Were it to, the signal is left as it was (said in the log), with no handler
// and out of signals(); the end that cannot take a handler off leaves one
// that sets nothing.
class TerminationSignals {
 public:
  // Gives SIGHUP, SIGINT and SIGTERM the handler that sets `flag` (its
  // signals()), and SIGPIPE one that does nothing, each unless its action
  // is SIG_IGN: an ignore inherited through execve (Linux v7.3-rc7
  // kernel/signal.c:flush_signal_handlers keeps SIG_IGN, resets handlers to
  // SIG_DFL), as nohup(1)'s SIGHUP or a non-interactive shell's `cmd &`
  // SIGINT, is the caller's choice, kept as libfuse keeps it. No other
  // action can be there: nothing in dcfs installs a handler before this.
  // `flag` must outlive the handlers.
  // Pinned: IgnoredSignalFactsTest.AnIgnoreSurvivesExecveAndAHandlerDoesNot
  static TerminationSignals Install(TerminationFlag &flag);

  TerminationSignals(TerminationSignals &&other) noexcept;
  TerminationSignals &operator=(TerminationSignals &&) = delete;
  TerminationSignals(const TerminationSignals &) = delete;
  TerminationSignals &operator=(const TerminationSignals &) = delete;
  ~TerminationSignals();

 private:
  explicit TerminationSignals(TerminationFlag *absl_nullable flag)
      : flag_(flag) {}

  // Null once moved from, or when made while another installation lived.
  TerminationFlag *absl_nullable flag_;
  // SIGHUP, SIGINT, SIGTERM and SIGPIPE: the signals Install handles.
  static constexpr size_t kHandled = 4;
  // The signals given a handler, for the end to put SIG_DFL back.
  absl::InlinedVector<int, kHandled> installed_;
};

// A signal the kernel drops unless a program asks for it (signal(7), "Ign"),
// for a descriptor whose notices dcfs does not want: fcntl(2)'s F_SETSIG, in
// place of SIGIO, which ends the process.
int SignalIgnoredByDefault();

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_TERMINATION_SIGNALS_H_
