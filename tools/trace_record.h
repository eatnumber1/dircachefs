// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_TRACE_RECORD_H_
#define DCFS_TOOLS_TRACE_RECORD_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

// The recording half of a trace test (formal/README.md, "Trace validation"):
// the run of a guest whose dcfs records its protocol events, and the serial
// log that it leaves. tools/trace_validate.h has the other half.
namespace dcfs {

// The text every line of the trace tools' output starts with.
inline constexpr std::string_view kTraceValidateName = "trace_validate: ";

// The status `wait_status` (as wait(2) gives it) stands for as a shell
// reports it: the exit status, or 128 plus the signal that killed the child.
int ShellExitStatus(int wait_status);

// What a failed guest run shows: the last lines of its output, then the
// failure line with its exit status.
std::string GuestFailure(std::string_view output, int wait_status);

// What a guest run left.
struct GuestRun {
  // GuestFailure of a run that failed, whose serial log counts for nothing;
  // "" for one that passed.
  std::string failure;
  std::string serial;
};

// Runs the guest: `argv` (GuestArgv, tools/trace_validate.h), with
// `temporary` for its own files and `outputs` for the serial log that
// run_qemu writes there. The serial log of a UML guest (`uml`) is its runner's
// output, which no file holds: it is written to `outputs` too. An error if the
// guest could not be started, or passed and left no serial log.
absl::StatusOr<GuestRun> RunGuest(const std::vector<std::string> &argv,
                                  bool uml, const std::string &temporary,
                                  const std::string &outputs);

}  // namespace dcfs

#endif  // DCFS_TOOLS_TRACE_RECORD_H_
