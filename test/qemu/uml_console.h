// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_UML_CONSOLE_H_
#define TEST_QEMU_UML_CONSOLE_H_

// The runner's reading of a UML guest's console, up to its limit. At the limit
// the guest is looked at (UmlProgress): one that shows progress runs on, and
// one that shows none across a look is HANG-SUSPECTED (the verdict is decided
// there, from what the console showed before). Only then is the
// guest asked for the state and stack of every task (uml_mconsole.h), and
// what the console shows after that request is the dump's, which the verdict
// never sees: a guest that ends before its limit never has sysrq output in its
// dmesg, and is judged exactly as a guest with no limit is.
#include <sys/types.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/time/time.h"
#include "bedrock/fd.h"
#include "test/qemu/uml_host_procs.h"
#include "test/qemu/uml_mconsole.h"
#include "test/qemu/uml_verdict.h"

namespace dcfs {

// The wait before the first look at a guest past its limit, and the longest
// wait between looks.
inline constexpr absl::Duration kFirstLookSlice = absl::Seconds(5);
inline constexpr absl::Duration kLongestLookSlice = absl::Seconds(30);

// What the runner can see of a guest's progress (F4021): the time-travel
// host's virtual time and the number of messages it has handled (its progress
// file; unknown without a host), and the CPU of the kernel's host processes
// in clock ticks. Any of them changing between two looks is progress.
struct UmlProgress {
  std::optional<std::uint64_t> time_ns;
  std::optional<std::uint64_t> messages = std::nullopt;
  std::int64_t cpu_ticks = 0;
  // The time the tree's tasks have waited on a run queue, in ns (the second
  // field of each task's schedstat, summed); nullopt when it cannot be read.
  // A look where nothing moved but this did is a guest waiting for a CPU, not
  // a hang. Not part of ==: it is not progress. A sampler that has no tree
  // reports 0.
  std::optional<std::int64_t> wait_ns = 0;
  bool operator==(const UmlProgress &other) const {
    return time_ns == other.time_ns && messages == other.messages &&
           cpu_ticks == other.cpu_ticks;
  }
};

// The progress as read now: the host's file `progress_file` ("" for none, or
// one not there: unknown) and the CPU of `kernel_pid` and its descendants
// (0 for none known: no ticks).
UmlProgress ReadUmlProgress(const std::string &progress_file, pid_t kernel_pid);

// The limit of one guest and the dump of it if it passes the limit: the boot's
// directory (where the kernel's management console is), when the limit passes
// (a reading of CLOCK_MONOTONIC as a duration; infinite for none), whether it
// has, what the console showed since the dump was asked for, and why asking
// failed ("" if it did not).
struct UmlLimitWatch {
  std::string directory;
  absl::Duration limit_at = absl::InfiniteDuration();
  // How long the console is read for the dump once the limit has passed. For a
  // guest not meant to hang it decides how much of the dump is kept, not the
  // verdict; for one meant to hang (`expected`) a dump cut short is a verdict
  // (a hang as meant fails with it), bounded by Bazel's own limit.
  absl::Duration dump_wait = absl::ZeroDuration();
  absl::Duration dump_end_at = absl::InfiniteDuration();
  // The limit is a wall time, but passing it is not the verdict: from then on
  // the guest is looked at, and is HANG-SUSPECTED only when a look shows no
  // progress (UmlProgress), or the kernel's tt-bound fired in a guest not
  // declared to spin. A guest that keeps advancing is left to Bazel's own
  // limit, which fails it. `sample` reads the progress; empty (no way to
  // look) and `expected` (a hang as meant) decide at the limit. `slice` is
  // the wait before the first look after the baseline, doubled each look up
  // to `max_slice`: it decides how often to look, never the verdict.
  absl::AnyInvocable<UmlProgress()> sample = {};
  absl::Duration slice = kFirstLookSlice;
  absl::Duration max_slice = kLongestLookSlice;
  // The baseline and when the next look is due, once the limit has passed.
  std::optional<UmlProgress> last_sample = std::nullopt;
  absl::Duration next_look_at = absl::InfiniteDuration();
  bool expired = false;
  // When Bazel's own limit is near enough that a guest still being looked at
  // must end now with its log (a reading of CLOCK_MONOTONIC; infinite for
  // none): the dump is taken and the run fails as PROGRESSING AT BAZEL'S
  // LIMIT, not HANG-SUSPECTED. It can only turn a run Bazel would kill anyway
  // into one that ends with its log, so it decides diagnostics, never a
  // verdict that would otherwise pass. `at_bazel_limit` says it came to that;
  // `starved_ns` is the run-queue wait the looks logged (the load).
  absl::Duration bazel_end_at = absl::InfiniteDuration();
  bool at_bazel_limit = false;
  std::int64_t starved_ns = 0;
  // --expect-hang: the limit is reached as meant, not suspected.
  bool expected = false;
  UmlHangDump dump = {};
  std::string send_error = {};
  // The UML kernel's host process (0 for none known) and, once the limit has
  // passed, its descendants as they were before the dump was asked for (the
  // guest's address spaces, uml_host_procs.h).
  pid_t kernel_pid = 0;
  // When the loop started reading the console, a reading of CLOCK_MONOTONIC:
  // the kernel was started just before, so the limit's age of it is from here.
  std::optional<absl::Duration> read_from = std::nullopt;
  std::optional<HostProcSnapshot> host_procs = std::nullopt;
  // Called once the dump is done and before the guest is killed, for a guest
  // past its limit: asks the time-travel host (ext mode) for its report, which
  // it can only give while the guest's socket is still open. Empty for none.
  absl::AnyInvocable<void()> report_host = {};
};

// Says `text` at once through write(2), in the order of the console's own
// lines (stdio would put it after them, or lose it if the runner is stopped).
void UmlAnnounce(std::string_view text);

// Copies the console `console` to standard output as it comes and feeds its
// lines to `verdict`, until the console ends or the guest restarts itself (its
// /init ran twice: it re-executes itself with the same pipe and disks and
// would go on to a second run). The limit is checked before the console is
// read, so a guest that prints without end still reaches it. At the limit
// (`watch->expired`) the dump is asked for and the lines after it go to
// `watch->dump`, until its end line, the end of the console, or `dump_wait`
// after the limit; or at once if the request could not be sent
// (`watch->send_error`). The guest's host processes are said (UML-HOST-PROC)
// before `kill_guest`, called unless the console ended by itself.
void StreamUmlConsole(const FileDescriptor &console, UmlVerdict *verdict,
                      UmlLimitWatch *watch,
                      absl::FunctionRef<void()> kill_guest);

}  // namespace dcfs

#endif  // TEST_QEMU_UML_CONSOLE_H_
