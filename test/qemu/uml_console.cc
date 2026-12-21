// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/uml_console.h"

// include-cleaner attributes CLOCK_MONOTONIC to this header, not <ctime>.
#include <bits/time.h>
// include-cleaner attributes POLLIN to this header, not <poll.h>.
#include <sys/poll.h>
#include <unistd.h>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <ctime>
#include <optional>
#include <string>
#include <string_view>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "test/qemu/uml_host_procs.h"
#include "test/qemu/uml_mconsole.h"
#include "test/qemu/uml_verdict.h"

namespace dcfs {
namespace {

// How much of the console is read at once: 64 KiB, the default capacity of
// the pipe the console is (pipe(7)).
constexpr std::size_t kConsoleReadBytes = 65536;

// The host's /proc, where the guest's address spaces are processes.
constexpr std::string_view kHostProc = "/proc";

// The clock the limit is read from, or why it could not be read (said here,
// and then there is no limit).
std::optional<absl::Duration> MonotonicNow() {
  absl::StatusOr<timespec> now = syscalls::clock_gettime(CLOCK_MONOTONIC);
  if (!now.ok()) {
    std::printf("uml_runner: no limit without a clock: %s\n",
                now.status().ToString().c_str());
    return std::nullopt;
  }
  return absl::DurationFromTimespec(*now);
}

// How long until the next deadline, the limit and then the end of the dump's
// reading: zero if it has passed, infinite if there is none.
absl::Duration UntilDeadline(const UmlLimitWatch &watch) {
  absl::Duration deadline = watch.expired ? watch.dump_end_at : watch.limit_at;
  std::optional<absl::Duration> now = MonotonicNow();
  if (!now.has_value() || deadline == absl::InfiniteDuration()) {
    return absl::InfiniteDuration();
  }
  return std::max(deadline - *now, absl::ZeroDuration());
}

enum class Wait { kReadable, kTimeout, kFailed };

// Waits until the console has something to read or `timeout` passes.
Wait WaitForConsole(const FileDescriptor &console, absl::Duration timeout) {
  syscalls::PollEntry waiting[] = {{.fd = console, .events = POLLIN}};
  absl::StatusOr<int> ready = syscalls::poll(waiting, timeout);
  if (!ready.ok()) {
    std::printf("uml_runner: %s\n", ready.status().ToString().c_str());
    return Wait::kFailed;
  }
  return *ready == 0 ? Wait::kTimeout : Wait::kReadable;
}

// The limit passed: what the guest has half printed is the verdict's, and then
// the dump is asked for. False when asking failed.
bool OnLimit(UmlLimitWatch *watch, std::string *pending, UmlVerdict *verdict) {
  watch->expired = true;
  if (!pending->empty()) verdict->Feed(*pending);
  pending->clear();
  // The verdict is fixed here, before anything that may take long.
  UmlAnnounce(watch->expected
                  ? "\numl_runner: the guest reached its limit as expected; "
                    "asking it for its tasks\n"
                  : "\numl_runner: HANG-SUSPECTED: the guest passed its "
                    "limit; asking it for its tasks\n");
  std::optional<absl::Duration> now = MonotonicNow();
  if (now.has_value()) watch->dump_end_at = *now + watch->dump_wait;
  // Before the dump is asked for: the sysrq work disturbs what is measured.
  if (watch->kernel_pid > 0) {
    std::optional<double> age;
    if (now.has_value() && watch->read_from.has_value()) {
      age = absl::ToDoubleSeconds(*now - *watch->read_from);
    }
    watch->host_procs = TakeHostProcSnapshot(kHostProc, watch->kernel_pid, age);
  }
  absl::Status sent = SendUmlDump(watch->directory);
  if (!sent.ok()) {
    watch->send_error = absl::StrCat("no dump: ", sent.ToString());
    UmlAnnounce(absl::StrCat("uml_runner: ", watch->send_error, "\n"));
  }
  return sent.ok();
}

// Passes each whole line of `pending` to the dump once the limit has passed,
// else to the verdict, and removes it.
void FeedLines(std::string *pending, UmlLimitWatch *watch,
               UmlVerdict *verdict) {
  std::size_t newline = 0;
  while ((newline = pending->find('\n')) != std::string::npos) {
    std::string_view line = std::string_view(*pending).substr(0, newline);
    if (watch->expired) {
      watch->dump.Feed(line);
    } else {
      verdict->Feed(line);
    }
    pending->erase(0, newline + 1);
  }
}

// Reads what the console has to standard output and, by lines, to the dump or
// the verdict. False when the console has ended.
bool CopyChunk(const FileDescriptor &console, std::string *pending,
               UmlLimitWatch *watch, UmlVerdict *verdict) {
  char buffer[kConsoleReadBytes];
  absl::StatusOr<std::size_t> count =
      syscalls::read(console, buffer, sizeof buffer);
  if (!count.ok()) {
    std::printf("uml_runner: console: %s\n", count.status().ToString().c_str());
    return false;
  }
  if (*count == 0) return false;
  BorrowedFd out(STDOUT_FILENO);
  // The reader of our output may be gone: the verdict is still ours.
  syscalls::write(out.get(), buffer, *count).IgnoreError();
  pending->append(buffer, *count);
  FeedLines(pending, watch, verdict);
  return true;
}

enum class Step { kGo, kStop, kEnded };

// One wait and what follows it: the limit passing (the dump is asked for), or
// a chunk of the console. kStop when asking or waiting failed, kEnded when
// the console ended.
Step OneStep(const FileDescriptor &console, std::string *pending,
             UmlLimitWatch *watch, UmlVerdict *verdict) {
  absl::Duration until = UntilDeadline(*watch);
  if (until == absl::ZeroDuration()) {
    if (watch->expired) {
      UmlAnnounce("uml_runner: the dump was cut short; the verdict stands\n");
      return Step::kStop;
    }
    return OnLimit(watch, pending, verdict) ? Step::kGo : Step::kStop;
  }
  Wait wait = WaitForConsole(console, until);
  if (wait == Wait::kFailed) return Step::kStop;
  if (wait == Wait::kTimeout) return Step::kGo;
  return CopyChunk(console, pending, watch, verdict) ? Step::kGo : Step::kEnded;
}

// Says what the host's processes of the guest were when the limit passed.
void AnnounceHostProcs(const UmlLimitWatch &watch) {
  if (!watch.host_procs.has_value()) return;
  for (const std::string &line : HostProcLines(*watch.host_procs)) {
    UmlAnnounce(absl::StrCat(line, "\n"));
  }
}

}  // namespace

void UmlAnnounce(std::string_view text) {
  BorrowedFd out(STDOUT_FILENO);
  syscalls::write(out.get(), text.data(), text.size()).IgnoreError();
}

void StreamUmlConsole(const FileDescriptor &console, UmlVerdict *verdict,
                      UmlLimitWatch *watch,
                      absl::FunctionRef<void()> kill_guest) {
  std::string pending;
  watch->read_from = MonotonicNow();
  Step step = Step::kGo;
  while (step == Step::kGo && !verdict->Rebooted() && !watch->dump.Ended()) {
    step = OneStep(console, &pending, watch, verdict);
  }
  AnnounceHostProcs(*watch);
  if (step != Step::kEnded) {
    if (watch->expired && watch->report_host) watch->report_host();
    kill_guest();
  } else if (!pending.empty()) {
    (watch->expired ? watch->dump.Feed(pending) : verdict->Feed(pending));
  }
}

}  // namespace dcfs
