// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The program CI's test driver runs in the signal tests, in place of the Bazel
// gate (the tests name it python3 in a directory on PATH): it says "ready" on
// standard error, waits for SIGINT or SIGTERM, says "signal N" and ends, with
// status 42 or, when CI_SIGNAL_CHILD_DIES is set, as the signal ends a
// process that does not handle it.
#include <bits/types/sigset_t.h>
// NOLINTNEXTLINE(modernize-deprecated-headers): SIG* are declared here.
#include <signal.h>
#include <sys/signalfd.h>

// NOLINTNEXTLINE(modernize-deprecated-headers): getenv is declared here.
#include <stdlib.h>

#include <cstddef>
#include <cstdio>

#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"

// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main() {
  constexpr int kEndedStatus = 42;
  sigset_t awaited;
  sigemptyset(&awaited);
  sigaddset(&awaited, SIGINT);
  sigaddset(&awaited, SIGTERM);
  if (!dcfs::syscalls::pthread_sigmask(SIG_BLOCK, awaited).ok()) return 1;
  absl::StatusOr<dcfs::FileDescriptor> signals =
      dcfs::syscalls::signalfd(awaited);
  if (!signals.ok()) {
    absl::FPrintF(stderr, "%s\n", signals.status().ToString());
    return 1;
  }
  absl::FPrintF(stderr, "ready\n");
  (void)std::fflush(stderr);
  signalfd_siginfo info = {};
  absl::StatusOr<size_t> got = dcfs::BackingRead(*signals, &info, sizeof(info));
  if (!got.ok()) {
    absl::FPrintF(stderr, "%s\n", got.status().ToString());
    return 1;
  }
  if (*got != sizeof(info)) return 1;
  absl::FPrintF(stderr, "signal %d\n", info.ssi_signo);
  (void)std::fflush(stderr);
  // getenv is safe here: the program has one thread, which sets no variable.
  // NOLINTNEXTLINE(concurrency-mt-unsafe): the one thread reads the variable.
  if (getenv("CI_SIGNAL_CHILD_DIES") == nullptr) return kEndedStatus;
  // The signal's default action, now that it is neither blocked nor pending.
  if (!dcfs::syscalls::pthread_sigmask(SIG_UNBLOCK, awaited).ok()) return 1;
  dcfs::syscalls::kill(dcfs::syscalls::getpid(),
                       static_cast<int>(info.ssi_signo))
      .IgnoreError();
  return 1;
}
