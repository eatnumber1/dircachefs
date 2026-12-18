// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TOOLS_TRACE_VALIDATE_H_
#define TOOLS_TRACE_VALIDATE_H_

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "re2/re2.h"

// Trace validation of a QEMU guest run (formal/README.md, "Trace
// validation"): the guest's dcfs records its protocol events, the serial log
// carries them, and TLC checks each trace against formal/Trace.tla (a file's
// against RevalTrace.tla, a nodeid's against LifetimeTrace.tla and
// IdentTrace.tla). This code reads the log and TLC's answers;
// trace_validate_main.cc runs the guest and TLC.
//
// A recorder line is `DCFS-TRACE <trace> <dir> <json>`; the lines of one
// (trace, dir) pair, from its "begin" line to a "cut" or "gone" line, are one
// trace file. A cut is a step the model does not have: `<category>: <detail>`.
namespace dcfs {

// What the tool runs, from the options file the Bazel rule writes: one
// `key=value` per line; `stage` and `guest_arg` as often as there are files
// and arguments.
struct TraceValidateOptions {
  // The guest run: the launcher that runs run-qemu.sh, run-qemu.sh and its
  // arguments. Empty `launcher` when `log` is given instead.
  std::string launcher;
  std::string run_qemu;
  std::vector<std::string> guest_args;
  // A serial log, or any file of trace lines, checked instead of a guest's.
  std::string log;
  std::string java;
  std::string classpath;  // ':'-separated
  // Whether the run kept the kernel's directory lock (the model's
  // KernelDirLock).
  bool lock = false;
  std::vector<std::string> stage;  // the .tla files TLC reads, by basename
  // The configuration of each kind of trace: the model's, or a known-bug
  // variant of it.
  std::string trace_cfg;
  std::string reval_cfg;
  std::string life_cfg;
  std::string ident_cfg;
  std::string allow_cuts;    // comma-separated categories
  std::string root;          // <trace>@<directory inode>, or ""
  std::string root_cuts;     // comma-separated categories
  std::string reject_trace;  // the trace that must be rejected, or ""
  // A pattern (CompilePattern) the first event no behavior of the model
  // explains must match.
  std::string reject_event;
  // The validation itself must fail, and its output match this
  // regular expression (a test of the validator's own rules).
  std::string expect_failure;
};

// An error for a missing required key, an unknown one or a line that is not
// `key=value`.
absl::StatusOr<TraceValidateOptions> ParseTraceValidateOptions(
    std::string_view text);

// The value of `name` in `entries`, the contents of /proc/self/environ: NAME=
// VALUE entries, each ended by a NUL (proc_pid_environ(5)); "" for a name that
// is not there. The tool reads its environment so, not through getenv, which
// clang-tidy's concurrency-mt-unsafe (enabled in .clang-tidy) flags.
std::string EnvironmentValue(std::string_view entries, std::string_view name);

// `path` if it is absolute, else `directory`/`path`.
std::string Absolute(std::string_view directory, std::string_view path);

// The command of the guest run: the launcher, which runs run-qemu.sh, then
// run-qemu.sh and its arguments. The launcher is argv[0] and run-qemu.sh
// argv[1], both made absolute from `cwd`: run-qemu.sh is started by the
// launcher and not by its own shebang (//tools:host_sh_structure_test).
std::vector<std::string> GuestArgv(const TraceValidateOptions &options,
                                   std::string_view cwd);

// The status `wait_status` (as wait(2) gives it) stands for as a shell
// reports it: the exit status, or 128 plus the signal that killed the child.
int ShellExitStatus(int wait_status);

// What a failed guest run shows: the last lines of its output, then the
// failure line with its exit status.
std::string GuestFailure(std::string_view output, int wait_status);

// The serial log of the run: the file the options name, or the one the guest
// left in `undeclared_dir`. An error if there is none.
absl::StatusOr<std::string> ReadSerialLog(const TraceValidateOptions &options,
                                          std::string_view cwd,
                                          std::string_view undeclared_dir);

// `pattern` as RE2 reads it in POSIX syntax with the longest match, which is
// what grep -E reads; an error for one RE2 cannot compile.
absl::StatusOr<std::unique_ptr<RE2>> CompilePattern(std::string_view pattern);

// Whether some line of `text` has `pattern` in it (grep reads "" as one empty
// line).
bool AnyLineMatches(std::string_view text, const RE2 &pattern);

// One trace file: where TLC reads it from and what it holds.
struct TraceFile {
  std::string name;      // "t@2", "reval/t@2", "life/t@2", "ident/t@2"
  std::string module;    // the TLC module that checks it
  std::string contents;  // the begin line, then one line per event
};

struct TraceSplit {
  // The traces, directories' first and each kind in the order of the files'
  // names: the order TLC checks them in.
  std::vector<TraceFile> files;
  // The traces that ended at a "cut" or "gone" line: (key, line), the key
  // `<trace>@<directory>` (`reval/...` for a file's).
  std::vector<std::pair<std::string, std::string>> ends;
  // The lines of the log that carry directories' traces, as the recorder
  // wrote them.
  std::vector<std::string> trace_lines;
  int64_t trace_line_count = 0;
  int64_t reval_line_count = 0;
  int64_t life_line_count = 0;
  int64_t ident_line_count = 0;
};

// Splits the serial log into traces.
TraceSplit SplitTraces(std::string_view serial);

// The name of the file a trace named `root` (`<trace>@<directory inode>`) is
// in, in TraceSplit's names.
std::string RootFileName(std::string_view root);

// What the tool prints for the cuts and for the root, and how many of them
// fail the run. `root_contents` is the root trace's file, "" if there is none.
struct CutCheck {
  std::string report;
  int bad_cuts = 0;
};
CutCheck CheckCuts(const TraceSplit &split, std::string_view allow_cuts,
                   std::string_view root, std::string_view root_cuts,
                   std::string_view root_contents);

// What the cuts the run allows are: the category of a cut line, "" if none.
std::string CutCategory(std::string_view json);

// What `Add` found for each trace of a run, and what the run must show.
class TraceTally {
 public:
  // An error if `reject_event` is not a LinePattern.
  static absl::StatusOr<TraceTally> Create(std::string reject_trace,
                                           std::string reject_event);

  // Counts one trace given TLC's answer: its exit status and output. `contents`
  // is the trace's file, `time` what TLC says it took. Returns what to print.
  std::string Add(const TraceFile &file, int tlc_status,
                  std::string_view output);

  // The coverage and the counts.
  std::string Summary() const;

  // Whether the run is as wanted. Appends the verdict line to `out`.
  bool Passed(int bad_cuts, std::string *out) const;

 private:
  TraceTally(std::string reject_trace, std::string reject_event,
             std::unique_ptr<RE2> reject_pattern);

  std::string reject_trace_;
  std::string reject_event_;
  std::unique_ptr<RE2> reject_pattern_;
  int valid_ = 0;
  int invalid_ = 0;
  int errors_ = 0;
  int empty_ = 0;
  bool rejected_as_expected_ = false;
  std::map<std::string, int64_t> coverage_;
};

// The text every line of the tool's output starts with.
inline constexpr std::string_view kTraceValidateName = "trace_validate: ";

}  // namespace dcfs

#endif  // TOOLS_TRACE_VALIDATE_H_
