// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_UML_CONSOLE_H_
#define TEST_QEMU_UML_CONSOLE_H_

// The runner's reading of a UML guest's console, up to its limit. The limit is
// the hang verdict: a guest still running at it is HANG-SUSPECTED (the verdict
// is decided there, from what the console showed before). Only then is the
// guest asked for the state and stack of every task (uml_mconsole.h), and
// what the console shows after that request is the dump's, which the verdict
// never sees: a guest that ends before its limit never has sysrq output in its
// dmesg, and is judged exactly as a guest with no limit is.
#include <sys/types.h>

#include <optional>
#include <string>
#include <string_view>

#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/time/time.h"
#include "dcfs/fd.h"
#include "test/qemu/uml_host_procs.h"
#include "test/qemu/uml_mconsole.h"
#include "test/qemu/uml_verdict.h"

namespace dcfs {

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
  bool expired = false;
  // --expect-hang: the limit is reached as meant, not suspected.
  bool expected = false;
  UmlHangDump dump;
  std::string send_error;
  // The UML kernel's host process (0 for none known) and, once the limit has
  // passed, its descendants as they were before the dump was asked for (the
  // guest's address spaces, uml_host_procs.h).
  pid_t kernel_pid = 0;
  // When the loop started reading the console, a reading of CLOCK_MONOTONIC:
  // the kernel was started just before, so the limit's age of it is from here.
  std::optional<absl::Duration> read_from;
  std::optional<HostProcSnapshot> host_procs;
  // Called once the dump is done and before the guest is killed, for a guest
  // past its limit: asks the time-travel host (ext mode) for its report, which
  // it can only give while the guest's socket is still open. Empty for none.
  absl::AnyInvocable<void()> report_host;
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
