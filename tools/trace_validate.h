// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TOOLS_TRACE_VALIDATE_H_
#define TOOLS_TRACE_VALIDATE_H_

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "bedrock/subprocess.h"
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
  // The list of the cuts guest runs end at (test/qemu/trace_cuts.txt), and
  // the suite whose lines in it this run's cuts must equal (CheckCutList);
  // both or neither.
  std::string cut_list;
  std::string cut_list_suite;
  // The guest runs the traced daemon (tla_trace_test's daemon): its lines
  // must carry run numbers and it must write every kind (CheckRun).
  bool daemon = false;
  // The guest is a UML one (tla_trace_test's uml): `launcher` is the UML
  // runner (test/qemu/uml_runner.cc), which no run-qemu.sh starts, and the
  // serial log is the console it copies to its own output, not a file.
  bool uml = false;
  // The exact expectations of a UML guest's run (test/qemu/trace_exact.txt,
  // CheckExact); with `cut_list_suite`, which names its lines. A UML guest
  // needs it and no other guest has it: the guests that repeat exactly are
  // held to exact numbers, the QEMU ones (whose counts move by a few) to
  // CheckRun's one valid trace of each kind.
  std::string exact_list;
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
// run-qemu.sh and its arguments (a UML guest's: the runner, which is the
// launcher, and its arguments). The launcher is argv[0] and run-qemu.sh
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

// Where the lines of one kind of trace went (the measurement of how much of
// a run the traces hold; formal/README.md, "Trace validation").
struct KindLines {
  int64_t lines = 0;      // the lines of the kind
  int64_t traced = 0;     // in a trace's file, its begin line included
  int64_t begins = 0;     // traces (a file's segments each count)
  int64_t cuts = 0;       // the cut lines that ended a trace
  int64_t gone = 0;       // the gone lines that ended a trace
  int64_t after_end = 0;  // of a trace that had ended: not checked
  int64_t untraced = 0;   // of no trace begun yet: not checked
  // Later begin lines of a trace that has begun, from a later daemon
  // process (another "run") of a directory's or nodeid's, which knows
  // nothing of the traces begun before it, or from a line with no run (a
  // test's recorder): dropped, and no event.
  int64_t repeats = 0;
};

struct TraceSplit {
  // The traces, directories' first and each kind in the order of the files'
  // names: the order TLC checks them in.
  std::vector<TraceFile> files;
  // The traces that ended at a "cut" or "gone" line: (key, line), the key
  // `<trace>@<directory>` (`reval/...` for a file's).
  std::vector<std::pair<std::string, std::string>> ends;
  // For each of `ends`, the events of its trace before that line.
  std::vector<int64_t> end_events;
  // By the module that checks the kind ("Trace", "RevalTrace", ...).
  absl::btree_map<std::string, KindLines> kinds;
  // What the lines break that the recorder promises, each a failure of the
  // run: a second begin of a trace within one run (the recorder begins a
  // trace once per daemon process; TraceRecorder::DaemonProcess).
  std::vector<std::string> problems;
  // Whether a line carries a run number: the log is a daemon's
  // (TraceRecorder::DaemonProcess stamps every line), not a test's recorder's.
  bool daemon = false;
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
// in, in TraceSplit's names: the trace's name made safe injectively, each
// '_' and each byte but a letter, digit, '.' and '-' as '_' and two hex
// digits.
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

// What TLC's output says of its run: the seconds of its "Finished in" line
// (TLC spells them "01s", "01min 05s", "01h 01min 05s"; 0 if none), and the
// states generated of its summary line ("N states generated, ..."; 0 if
// none).
int64_t TlcSeconds(std::string_view output);
int64_t TlcStates(std::string_view output);

// What the cuts the run allows are: the category of a cut line, "" if none.
std::string CutCategory(std::string_view json);

// The cuts of the run as lines of test/qemu/trace_cuts.txt, sorted: `<suite>
// <kind> <why> at <path> #<n>`, the kind `dir` (a directory's trace) or
// `file`, the why the cut line's (its category and detail, as the line
// spells them), the path where its trace began (the line's "path", "?" if
// it has none), and n counting the cuts alike in all of these from 1. Keyed
// on what a cut is and where, not on the inode it falls in: an inode number
// is the order rows were made in, which a listing's order decides.
std::vector<std::string> CutLines(const TraceSplit &split,
                                  std::string_view suite);

// Compares the run's cuts (CutLines) with the lines of `listed` (the cut
// list's text: `#` comments, blank lines, and lines of every suite) that
// start with `suite` and a space. Each cut not listed and each listed line
// the run did not reach is one bad cut: the list holds exactly the cuts the
// run ends at, so a new cut fails the run (a narrower check, or a new step
// the model lacks), and so does a cut that went (the line must go: the list
// only shrinks). The report says where each cut fell.
CutCheck CheckCutList(const TraceSplit &split, std::string_view suite,
                      std::string_view listed);

// The categories of the cuts `listed` holds for `suite`, comma-separated
// (CheckCuts's allow_cuts): a run with a cut list allows the categories it
// lists, and CheckCutList checks the cuts themselves.
std::string ListedCategories(std::string_view listed, std::string_view suite);

// What `Add` found for each trace of a run, and what the run must show.
class TraceTally {
 public:
  // An error if `reject_event` is not a pattern (CompilePattern).
  static absl::StatusOr<TraceTally> Create(std::string reject_trace,
                                           std::string reject_event);

  // Counts one trace given TLC's answer: its exit status and output. `contents`
  // is the trace's file, `time` what TLC says it took. Returns what to print.
  std::string Add(const TraceFile &file, int tlc_status,
                  std::string_view output);

  // The coverage and the counts.
  std::string Summary() const;

  // The valid traces of a kind, by the module that checks it ("Trace",
  // "RevalTrace", ...).
  int64_t ValidOf(std::string_view module) const;

  // The events the valid traces of a kind hold (the table's "validated").
  int64_t ValidatedOf(std::string_view module) const;

  // The table of the run, one row per kind of trace (formal/README.md,
  // "Trace validation"): where its lines went (`split`), its traces and
  // how many were valid, its events and how many of them valid traces hold,
  // the share of the events that were checked (those of valid traces, of
  // all events before and after the traces' cuts), and TLC's seconds and
  // states generated, summed over its traces. Printed, never compared: the
  // run's verdict does not depend on it.
  std::string Table(const TraceSplit &split) const;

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
  absl::btree_map<std::string, int64_t> coverage_;
  // By module: what Add saw of its traces.
  struct KindTally {
    int64_t traces = 0;
    int64_t valid = 0;
    int64_t events = 0;
    int64_t validated = 0;  // the events of its valid traces
    int64_t tlc_seconds = 0;
    int64_t states = 0;
  };
  absl::btree_map<std::string, KindTally> kinds_;
};

// The pinned numbers of a run that repeats exactly (a UML guest's): the lines
// of `expected` (test/qemu/trace_exact.txt) of `suite` are `<suite> kind
// <module> valid N events M` (the run's valid traces of a kind and the events
// in them) or `<suite> cut <cut line less its suite> after E` (the events
// before that cut, CutLines). Compared both ways: each difference is one bad
// cut, its report naming the suite, kind or cut, the expected and the actual
// number. No line of the suite, a kind of the four without one, a 0, a cut
// without one and a line no cut reaches each fail.
CutCheck CheckExact(const TraceSplit &split, const TraceTally &tally,
                    std::string_view suite, std::string_view expected);

// Everything the run is judged by besides TLC's verdicts (tally.Passed):
// the split's problems, the cuts and the root (CheckCuts, its categories
// the cut list's if there is one), the cut list (CheckCutList), from its
// text ("" when the options name none) and the root trace's file; the
// declaration `daemon` against the log both ways: a daemon's run needs run
// numbers and a valid trace of each of the recorder's four kinds
// (dcfs/testonly/main_recorder.cc), and run numbers need the declaration;
// and a UML guest's CheckExact of `exact`, its `exact_list`'s text.
CutCheck CheckRun(const TraceSplit &split, const TraceTally &tally,
                  const TraceValidateOptions &options,
                  std::string_view cut_list, std::string_view root_contents,
                  std::string_view exact = "");

// The text every line of the tool's output starts with.
inline constexpr std::string_view kTraceValidateName = "trace_validate: ";

// The answer of one TLC run, as the tally takes it (TraceTally::Add).
struct TlcAnswer {
  // False: the trace has no events and TLC was not asked.
  bool ran = false;
  // The shell's exit status (a signal's death is 128 plus its number), or
  // kTlcNotStarted.
  int status = 0;
  std::string output;
};

// The status of a run that could not be started, the shell's own for a
// command it cannot run; the output then says why.
inline constexpr int kTlcNotStarted = 127;

// Starts TLC on one trace and waits for it. Called from several threads at
// once.
using TlcRunner =
    absl::FunctionRef<absl::StatusOr<ProgramRun>(const TraceFile &)>;

// How many TLC runs may overlap: `hardware_threads` (what the process may
// use), less what the contents of the cgroup's cpu.max (empty if there is
// none) allow, between 1 and `most`.
int ParallelRuns(int hardware_threads, std::string_view cpu_max, int most);

// How many workers (threads, the caller's among them) take `jobs` runs when
// `limit` may overlap: no more than the limit, none that has no job, one at
// least.
int TlcWorkers(int limit, int jobs);

// What RunTlcOnAll did: the answers, and the workers it started.
struct TlcRuns {
  std::vector<TlcAnswer> answers;
  int workers = 0;
};

// `runner` on each of `files` that has events, at most `limit` at once, each
// trace by a run of its own. The answer of file i is the i-th, whatever order
// the runs end in. A run that cannot be started answers kTlcNotStarted with
// the reason as its output, and costs no other trace its answer.
TlcRuns RunTlcOnAll(const std::vector<TraceFile> &files, int limit,
                    TlcRunner runner);

// Takes the answers into `tally`, in the order of `files`; what to print.
// A run that failed, died by a signal or printed nothing is an error of its
// trace, never a valid one, whatever it printed before.
std::string TallyTlcAnswers(const std::vector<TraceFile> &files,
                            const std::vector<TlcAnswer> &answers,
                            TraceTally &tally);

}  // namespace dcfs

#endif  // TOOLS_TRACE_VALIDATE_H_
