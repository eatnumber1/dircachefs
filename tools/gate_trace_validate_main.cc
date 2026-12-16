// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs the unit tests of the Bazel gate with the gate's trace on, then has TLC
// check each test's trace against formal/GateTrace.tla (formal/README.md,
// "Trace validation of the gate"). //formal:trace.bzl's tla_gate_trace_test
// runs it, with the options file it writes named by
// $DCFS_GATE_TRACE_OPTIONS (tools/gate_trace_validate.h, Options). The exit
// code is 0 for a pass, 1 for a failure and 2 when the check could not be made.
#include <sys/stat.h>
#include <sys/wait.h>

#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/strip.h"
#include "dcfs/status.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "tools/gate_trace_validate.h"

namespace {

using ::dcfs::gate_trace::Options;
using ::dcfs::gate_trace::Tally;
using ::dcfs::gate_trace::TraceResult;

// The path of env(1), which sets what a child's environment holds: the tool
// has no setenv (clang-tidy's concurrency-mt-unsafe, enabled in .clang-tidy,
// flags it).
constexpr std::string_view kEnv = "/usr/bin/env";

// Runs `command` under env(1) with `settings` (NAME=VALUE) in its
// environment: the exit status and the output.
absl::StatusOr<dcfs::ProgramRun> RunWith(
    const std::vector<std::string> &settings,
    const std::vector<std::string> &command,
    dcfs::Capture capture = dcfs::Capture::kOutput) {
  std::vector<std::string> argv = {"env"};
  absl::c_copy(settings, std::back_inserter(argv));
  absl::c_copy(command, std::back_inserter(argv));
  return dcfs::RunProgram(kEnv, argv, capture);
}

// TLC on one trace: -deadlock because the trace ends where the model may
// have more to do; one worker because the search is a line. The JVM and TLC
// flags (-Xmx1g, -Xss16m, -coverage 60) are chosen: the ones
// formal/trace_validate.sh:259-261 runs TLC with on the traces of the other
// specs; no source gives better ones for this spec.
absl::StatusOr<TraceResult> CheckTrace(const Options &options,
                                       std::string_view name,
                                       const std::string &path,
                                       std::string_view trace) {
  std::string cfg = options.cfg.empty() ? absl::StrCat(options.spec_dir, "/",
                                                       options.spec, ".cfg")
                                        : options.cfg;
  ASSIGN_OR_RETURN(
      dcfs::ProgramRun run,
      RunWith({absl::StrCat("DCFS_TRACE=", path)},
              {options.java,
               "-XX:+UseParallelGC",
               "-XX:TieredStopAtLevel=1",
               "-Xmx1g",
               "-Xss16m",
               absl::StrCat("-Djava.io.tmpdir=", options.tmpdir),
               "-cp",
               options.classpath,
               "tlc2.TLC",
               "-deadlock",
               "-workers",
               "1",
               "-coverage",
               "60",
               "-cleanup",
               "-metadir",
               absl::StrCat(options.tmpdir, "/states-", name),
               "-config",
               cfg,
               absl::StrCat(options.spec_dir, "/", options.spec)}));
  if (!WIFEXITED(run.wait_status)) {
    return dcfs::InternalErrorBuilder()
           << "TLC died on " << name << " (wait status " << run.wait_status
           << ")";
  }
  return dcfs::gate_trace::Judge(WEXITSTATUS(run.wait_status), run.output,
                                 trace);
}

// Runs the test with its trace directory set; whether it passed.
absl::StatusOr<bool> RunTest(const Options &options,
                             const std::string &traces) {
  // F941/Main 388: a timeout used to erase all progress. Inherit the test's
  // output (subprocess.h: Capture::kNothing), and name each unittest before
  // it runs, so a blocked test remains identifiable without a timing probe.
  absl::FPrintF(stderr, "gate_trace_validate: running test: %s\n",
                options.test);
  std::vector<std::string> command = {options.test, "-v"};
  for (const std::string &filter : options.test_filters) {
    command.emplace_back("-k");
    command.push_back(filter);
  }
  ASSIGN_OR_RETURN(dcfs::ProgramRun test,
                   RunWith({absl::StrCat(options.trace_env, "=", traces)},
                           command, dcfs::Capture::kNothing));
  if (test.wait_status != 0) {
    absl::PrintF(
        "gate_trace_validate: FAIL: the test failed (wait status %d)\n",
        test.wait_status);
  }
  return test.wait_status == 0;
}

// The files the map of actions is checked against.
absl::StatusOr<std::vector<std::string>> MapFailures(const Options &options,
                                                     const Tally &tally) {
  ASSIGN_OR_RETURN(std::string map,
                   dcfs::gate_trace::ReadFile(options.actions));
  std::string model_file = absl::StrCat(options.model, ".tla");
  std::string trace_file = absl::StrCat(options.spec, ".tla");
  ASSIGN_OR_RETURN(std::string gate_tla,
                   dcfs::gate_trace::ReadFile(
                       absl::StrCat(options.spec_dir, "/", model_file)));
  ASSIGN_OR_RETURN(std::string trace_tla,
                   dcfs::gate_trace::ReadFile(
                       absl::StrCat(options.spec_dir, "/", trace_file)));
  return dcfs::gate_trace::CheckActionMap(options.actions, map, gate_tla,
                                          trace_tla, tally.taken(), model_file,
                                          trace_file);
}

// Runs the test and checks the traces it wrote; whether the run passed.
absl::StatusOr<bool> Validate(const Options &options) {
  if (options.tmpdir.empty()) {
    return dcfs::InvalidArgumentErrorBuilder() << "TEST_TMPDIR is not set";
  }
  std::string traces = absl::StrCat(options.tmpdir, "/gate_traces");
  // chosen: owner-only; only this process and its children use the directory.
  constexpr mode_t kPrivate = 0700;
  RETURN_IF_ERROR(dcfs::syscalls::mkdir(traces, kPrivate));
  ASSIGN_OR_RETURN(bool test_passed, RunTest(options, traces));
  if (!test_passed) return false;
  Tally tally(options.reject_trace, options.reject_event);
  ASSIGN_OR_RETURN(std::vector<std::string> names,
                   dcfs::gate_trace::ListDirectoryNames(traces));
  for (const std::string &file : names) {
    std::string_view name = file;
    if (!absl::ConsumeSuffix(&name, ".jsonl")) continue;
    std::string path = absl::StrCat(traces, "/", file);
    ASSIGN_OR_RETURN(std::string trace, dcfs::gate_trace::ReadFile(path));
    if (trace.empty()) continue;
    auto events = absl::c_count(trace, '\n');
    absl::FPrintF(stderr,
                  "gate_trace_validate: checking trace: %s (%d events)\n", name,
                  events);
    ASSIGN_OR_RETURN(TraceResult result,
                     CheckTrace(options, name, path, trace));
    absl::PrintF("%s", tally.Add(name, events, result));
  }
  absl::PrintF("%s", tally.Summary());
  std::vector<std::string> map_failures;
  if (!tally.rejecting()) {
    ASSIGN_OR_RETURN(map_failures, MapFailures(options, tally));
  }
  std::string verdict;
  bool passed = tally.Passed(map_failures, &verdict);
  absl::PrintF("%s", verdict);
  return passed;
}

// The options the rule wrote, with the test's own directory.
absl::StatusOr<Options> ReadOptions() {
  ASSIGN_OR_RETURN(std::string environment,
                   dcfs::gate_trace::ReadFile("/proc/self/environ"));
  std::string path = dcfs::gate_trace::EnvironmentValue(
      environment, "DCFS_GATE_TRACE_OPTIONS");
  if (path.empty()) {
    return dcfs::InvalidArgumentErrorBuilder()
           << "DCFS_GATE_TRACE_OPTIONS names no options file";
  }
  ASSIGN_OR_RETURN(std::string text, dcfs::gate_trace::ReadFile(path));
  ASSIGN_OR_RETURN(Options options, dcfs::gate_trace::ParseOptions(text));
  options.tmpdir =
      dcfs::gate_trace::EnvironmentValue(environment, "TEST_TMPDIR");
  return options;
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main() {
  absl::StatusOr<Options> options = ReadOptions();
  absl::StatusOr<bool> passed = options.ok()
                                    ? Validate(*options)
                                    : absl::StatusOr<bool>(options.status());
  if (!passed.ok()) {
    absl::FPrintF(stderr, "gate_trace_validate: %s\n",
                  passed.status().ToString());
    return 2;
  }
  return *passed ? 0 : 1;
}
