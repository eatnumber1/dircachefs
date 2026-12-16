// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TOOLS_GATE_TRACE_VALIDATE_H_
#define TOOLS_GATE_TRACE_VALIDATE_H_

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"

// What the trace validation of the Bazel gate decides (formal/README.md,
// "Trace validation of the gate"): TLC checks each trace the gate wrote
// against formal/GateTrace.tla, and this code reads TLC's answer. The tool
// that runs TLC is gate_trace_validate_main.cc.
namespace dcfs {

// What the tool runs, from the options file the Bazel rule writes: one
// `key=value` per line, `test_filter` as often as there are filters.
struct GateTraceOptions {
  std::string test;                       // the test whose gate writes traces
  std::vector<std::string> test_filters;  // unittest -k patterns for it
  std::string java;
  std::string classpath;
  std::string spec_dir;  // GateTrace.tla, gate.tla, GateTrace.cfg
  // Another model's trace validation (formal/MergeTrace.tla): the trace spec
  // (its .cfg is the default configuration), the model it extends and the
  // environment variable that names the directory the test writes traces to.
  std::string spec = "GateTrace";
  std::string model = "gate";
  std::string trace_env = "DCFS_BAZEL_GATE_TRACE_DIR";
  std::string actions;  // the map of the model's actions to the trace spec's
  std::string cfg;      // replaces GateTrace.cfg (a known bug as the model)
  std::string reject_trace;  // the trace that must be rejected, or ""
  std::string reject_event;  // what the rejection must show (a substring)
  std::string tmpdir;        // not in the file: the test's own ($TEST_TMPDIR)
};

// The contents of the file at `path`, and the names in the directory at `path`
// (sorted): what the tool reads. They are here, not in the tool, so that the
// tool does not link //dcfs/testonly:files. `ListDirectoryNames`, not
// `ListDirectory`, which is that library's name in dcfs too.
absl::StatusOr<std::string> ReadTraceFile(std::string_view path);
absl::StatusOr<std::vector<std::string>> ListDirectoryNames(
    std::string_view path);

// The value of `name` in `entries`, the contents of /proc/self/environ: NAME=
// VALUE entries, each ended by a NUL (proc_pid_environ(5)); "" for a name that
// is not there. The tool reads its environment so, not through getenv, which
// clang-tidy's concurrency-mt-unsafe (enabled in .clang-tidy) flags.
std::string EnvironmentValue(std::string_view entries, std::string_view name);

// An error for a missing required key, an unknown one or a line that is not
// `key=value`.
absl::StatusOr<GateTraceOptions> ParseGateTraceOptions(std::string_view text);

enum class TraceVerdict {
  kValid,        // the model explains every event
  kUnexplained,  // the model explains the events before `event`, not it
  kInvariant,    // a state of the trace breaks an invariant of the model
  kError,        // TLC failed
};

struct TraceResult {
  TraceVerdict verdict = TraceVerdict::kError;
  int tlc_status = 0;
  int64_t depth = 0;  // TLC's depth: events matched plus one
  // kUnexplained: the first event the model cannot explain; kInvariant: the
  // line TLC prints for the invariant; kError: the end of TLC's output.
  std::string event;
  std::string previous;  // kUnexplained: the event before it, "" for the first
  // The states each action of GateTrace.tla generated (TLC's coverage, the
  // first number of each line), for a run that ended without an error.
  std::map<std::string, int64_t> taken;
};

// TLC's answer for one trace: its exit status (11 to 13 are findings, 75 and
// up errors in the specification), its output and the trace's lines. TLC
// reports the depth of its search, one more than the number of events it could
// match, so all of them if the trace is valid.
TraceResult JudgeTrace(int tlc_status, std::string_view output,
                       std::string_view trace);

// What `JudgeTrace` found over the traces of a run, and what the run must show.
class TraceTally {
 public:
  TraceTally(std::string reject_trace, std::string reject_event)
      : reject_trace_(std::move(reject_trace)),
        reject_event_(std::move(reject_event)) {}

  // Counts one trace (`events` lines long); returns what to print for it.
  std::string Add(std::string_view name, int64_t events,
                  const TraceResult &result);

  // The summary: the actions the valid traces took and the counts.
  std::string Summary() const;

  // Whether the run is as wanted: with a trace to reject, that trace rejected
  // as expected and no TLC error; else every trace valid, at least one trace,
  // and no failure in `map_failures`. Appends the verdict line to `out`.
  bool Passed(const std::vector<std::string> &map_failures,
              std::string *out) const;

  const std::map<std::string, int64_t> &taken() const { return taken_; }
  bool rejecting() const { return !reject_trace_.empty(); }

 private:
  std::string reject_trace_;
  std::string reject_event_;
  int valid_ = 0;
  int invalid_ = 0;
  int errors_ = 0;
  bool rejected_as_expected_ = false;
  std::map<std::string, int64_t> taken_;
};

// What is wrong with the map of actions (`map`: lines `ModelAction T_Action`,
// or `ModelAction -` and the reason it has no event): every action of
// `gate_tla` and every T_ action of `trace_tla` must be in it, each action
// without an event has a reason, and some trace took every T_ action it
// names. `name` is the map's name in the messages, `model_file` and
// `trace_file` those of the two specs.
std::vector<std::string> CheckActionMap(
    std::string_view name, std::string_view map, std::string_view gate_tla,
    std::string_view trace_tla, const std::map<std::string, int64_t> &taken,
    std::string_view model_file = "gate.tla",
    std::string_view trace_file = "GateTrace.tla");

}  // namespace dcfs

#endif  // TOOLS_GATE_TRACE_VALIDATE_H_
