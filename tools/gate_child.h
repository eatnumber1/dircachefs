// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A program the history gate runs for minutes (Bazel, a tool), which a SIGTERM
// or SIGINT of the gate must end, with every process it started, before the
// gate puts the checkout back.
#ifndef DCFS_TOOLS_GATE_CHILD_H_
#define DCFS_TOOLS_GATE_CHILD_H_

#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "dcfs/fd.h"

namespace dcfs::gate {

// Which of the child's streams reach the sink; the other is the gate's own.
enum class Streams {
  kBoth,    // standard output and error, interleaved
  kStderr,  // standard error alone
};

struct ChildOptions {
  // Variables (name, value) added to, or replacing in, the gate's environment.
  std::span<const std::pair<std::string, std::string>> environment;
  Streams streams = Streams::kBoth;
  // The directories `ps` and the program names are searched for in.
  std::string_view path;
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

}  // namespace dcfs::gate

#endif  // DCFS_TOOLS_GATE_CHILD_H_
