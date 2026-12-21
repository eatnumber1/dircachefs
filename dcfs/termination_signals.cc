// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/termination_signals.h"

// The SIG* names: include-cleaner looks for them in <signal.h>, not
// <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the names' header.
#include <signal.h>

#include <array>
#include <atomic>
#include <utility>

#include "dcfs/syscalls.h"

namespace dcfs {
namespace {

// The flag of the installation that lives, which the handler sets; null
// while none does. A handler reads it, so it is a lock-free atomic.
// Invariant: it is not null while OnTerminationSignal is any signal's
// handler, since Install sets it before its first sigaction, the
// destructor clears it after its last, and only the installation that set
// it installs handlers or clears it (Install's compare-exchange).
static_assert(std::atomic<TerminationFlag *>::is_always_lock_free);
std::atomic<TerminationFlag *> g_flag{nullptr};

void OnTerminationSignal(int) { g_flag.load(std::memory_order_relaxed)->Set(); }

// SIGPIPE's: nothing, but a handler, so the signal interrupts a wait
// (EINTR) instead of ending the process, as libfuse's do_nothing.
void OnSigpipe(int) {}

}  // namespace

TerminationSignals TerminationSignals::Install(TerminationFlag &flag) {
  // One installation at a time (the header's comment): another living, this
  // one installs nothing.
  if (TerminationFlag *none = nullptr;
      !g_flag.compare_exchange_strong(none, &flag, std::memory_order_relaxed)) {
    return TerminationSignals(nullptr);
  }
  TerminationSignals installed(&flag);
  // libfuse 3.18.2's teardown_sigs and ignore_sigs.
  constexpr std::array<std::pair<int, syscalls::SignalHandler>, kHandled>
      kHandlers = {{{SIGHUP, OnTerminationSignal},
                    {SIGINT, OnTerminationSignal},
                    {SIGTERM, OnTerminationSignal},
                    {SIGPIPE, OnSigpipe}}};
  for (auto [sig, handler] : kHandlers) {
    // Neither call fails (Install's comment): a failure would read as
    // SIG_DFL, and leave the signal's action as it was.
    // SIG_IGN or SIG_DFL (the header says why no handler can be there): an
    // ignore is kept (Install's comment).
    if (syscalls::sigaction_handler(sig).value_or(SIG_DFL) == SIG_IGN) continue;
    syscalls::sigaction(sig, handler).IgnoreError();
    installed.installed_.push_back(sig);
    // What SessionLoop::Run blocks and reads: a termination signal whose
    // handler this is, never an ignored one, which blocked would no longer
    // be ignored (kernel/signal.c:sig_ignored, Linux v7.3-rc7).
    // sigaddset(3) fails only for an invalid signal.
    if (handler == OnTerminationSignal) sigaddset(&flag.signals_, sig);
  }
  return installed;
}

TerminationSignals::TerminationSignals(TerminationSignals &&other) noexcept
    : flag_(std::exchange(other.flag_, nullptr)),
      installed_(std::exchange(other.installed_, {})) {}

TerminationSignals::~TerminationSignals() {
  // Moved from (the handlers went with it), or made while another
  // installation lived (none were installed).
  if (flag_ == nullptr) return;
  // Nothing else in dcfs sets these signals' actions, so each still has
  // the handler installed: SIG_DFL goes back (libfuse's
  // fuse_remove_signal_handlers, which checks for its own handler first).
  // Its failure has no cause (Install's comment).
  for (int sig : installed_) syscalls::sigaction(sig, SIG_DFL).IgnoreError();
  // sigemptyset(3) fails only for a null set.
  sigemptyset(&flag_->signals_);
  // g_flag is flag_ (Install's compare-exchange set it, and no other
  // installation changes it while this one lives), so this clears it.
  TerminationFlag *mine = flag_;
  g_flag.compare_exchange_strong(mine, nullptr, std::memory_order_relaxed);
}

}  // namespace dcfs
