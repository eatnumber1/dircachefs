// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A program the presubmit runs for minutes (Bazel, a tool), which a SIGTERM
// or SIGINT of the presubmit must end, with every process it started, before
// the presubmit puts the checkout back.
#ifndef DCFS_TOOLS_PRESUBMIT_CHILD_H_
#define DCFS_TOOLS_PRESUBMIT_CHILD_H_

#include <sys/types.h>

#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace dcfs {

// Which of the child's streams reach the sink; the other is the presubmit's
// own.
enum class ChildStreams {
  kBoth,    // standard output and error, interleaved
  kStderr,  // standard error alone
  kStdout,  // standard output alone
};

struct ChildOptions {
  // Variables (name, value) added to, or replacing in, the presubmit's
  // environment.
  std::span<const std::pair<std::string, std::string>> environment = {};
  ChildStreams streams = ChildStreams::kBoth;
  // The directories `ps` and the program names are searched for in.
  std::string_view path = {};
};

struct ChildResult {
  // As a shell reports it: 128 plus the signal for a death by signal.
  int exit_code = 0;
  // A signal arrived on `signals`: the child and its descendants were killed.
  bool interrupted = false;
};

// Runs the program at `program` (not searched for) with `argv` and waits for
// it, passing its output to `sink` as it arrives. `signals` is a signalfd (the
// caller has blocked its signals): when it is readable the whole process tree
// of the child is killed, deepest first, and the call returns `interrupted`.
absl::StatusOr<ChildResult> RunWatched(
    std::string_view program, std::span<const std::string> argv,
    const ChildOptions &options, const FileDescriptor &signals,
    absl::FunctionRef<void(std::string_view)> sink);

// The parent of process `pid` from /proc/PID/stat, 0 if it cannot be read (the
// process is gone).
pid_t ProcessParentOf(pid_t pid);

// Sends `sig` to `pid` only if it is a child of `parent`: a pid that has been
// reused by another process, whose parent differs, is not signalled, nor is a
// process that is gone (both OK); a process that ends after the check gives
// ESRCH.
absl::Status SignalChildOf(pid_t pid, pid_t parent, int sig);

}  // namespace dcfs

#endif  // DCFS_TOOLS_PRESUBMIT_CHILD_H_
