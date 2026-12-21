// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Trace validation of a QEMU guest run (formal/README.md, "Trace validation"):
// runs a guest whose dcfs records its protocol events, collects the traces from
// the serial log and has TLC check each against formal/Trace.tla (or, with a
// log in the options, checks the traces of that file instead of a guest's).
// //formal:trace.bzl's tla_trace_test and tla_trace_log_test run it, with the
// options file they write named by $DCFS_TRACE_VALIDATE_OPTIONS
// (tools/trace_validate.h, TraceValidateOptions). The exit code is 0 for a
// pass, 1 for a failure and 2 when the check could not be made.
#include <sys/types.h>

#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "dcfs/status.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/files.h"
#include "re2/re2.h"
#include "tools/trace_validate.h"

namespace {

using ::dcfs::TraceFile;
using ::dcfs::TraceTally;
using ::dcfs::TraceValidateOptions;

// chosen: owner-only; only this process and its children use the directories.
constexpr mode_t kPrivate = 0700;

// Everything the run says, kept for a test that expects the validation to
// fail with a given text.
class Transcript {
 public:
  void Say(std::string_view text) {
    absl::PrintF("%s", text);
    text_.append(text);
  }
  const std::string &text() const { return text_; }

 private:
  std::string text_;
};

std::string Safe(std::string_view name) {
  std::string out(name);
  for (char &c : out) {
    if (c == '/') c = '_';
  }
  return out;
}

std::string Basename(std::string_view path) {
  return std::string(path.substr(path.rfind('/') + 1));
}

// The serial log: the guest's, or the log the options name. Fails the run
// (`*failed`) when the guest run does.
absl::StatusOr<std::string> SerialLog(const TraceValidateOptions &options,
                                      std::string_view cwd,
                                      std::string_view undeclared,
                                      Transcript *say, bool *failed) {
  if (options.log.empty()) {
    std::vector<std::string> argv = dcfs::GuestArgv(options, cwd);
    // Measured for the table's reader only: no verdict depends on it.
    const absl::Time start = absl::Now();
    ASSIGN_OR_RETURN(dcfs::ProgramRun run,
                     dcfs::RunProgram(argv[0], argv, dcfs::Capture::kOutput));
    if (run.wait_status != 0) {
      say->Say(dcfs::GuestFailure(run.output, run.wait_status));
      *failed = true;
      return std::string();
    }
    say->Say(absl::StrCat(dcfs::kTraceValidateName, "the guest run passed (",
                          absl::ToInt64Seconds(absl::Now() - start),
                          " s of wall time)\n"));
  }
  return dcfs::ReadSerialLog(options, cwd, undeclared);
}

// Copies the model's files into TLC's directory, which TLC writes its own
// files into.
absl::Status Stage(const TraceValidateOptions &options,
                   const std::string &tlc) {
  auto copy = [&tlc](const std::string &from,
                     const std::string &to) -> absl::Status {
    ASSIGN_OR_RETURN(std::string contents, dcfs::ReadFileToString(from));
    return dcfs::WriteStringToFile(absl::StrCat(tlc, "/", to), contents);
  };
  for (const std::string &path : options.stage) {
    RETURN_IF_ERROR(copy(path, Basename(path)));
  }
  RETURN_IF_ERROR(copy(options.trace_cfg, "Trace.cfg"));
  RETURN_IF_ERROR(copy(options.reval_cfg, "RevalTrace.cfg"));
  RETURN_IF_ERROR(copy(options.life_cfg, "LifetimeTrace.cfg"));
  return copy(options.ident_cfg, "IdentTrace.cfg");
}

// TLC on one trace: -deadlock because the trace ends where the model may have
// more to do; one worker because the search is a line.
// chosen: the JVM and TLC flags (-Xmx1g, -Xss16m, -coverage 60) are the ones
// formal/trace_validate.sh ran TLC with; no source gives better ones.
absl::Status CheckOne(const TraceValidateOptions &options, std::string_view cwd,
                      const std::string &work, const TraceFile &file,
                      TraceTally *tally, Transcript *say) {
  std::string safe_name = Safe(file.name);
  std::string tlc = absl::StrCat(work, "/tlc");
  std::string path = absl::StrCat(work, "/traces/", safe_name, ".jsonl");
  RETURN_IF_ERROR(dcfs::WriteStringToFile(path, file.contents));
  std::vector<std::string> classpath;
  for (std::string_view entry : absl::StrSplit(options.classpath, ':')) {
    classpath.push_back(dcfs::Absolute(cwd, entry));
  }
  std::string java = dcfs::Absolute(cwd, options.java);
  std::vector<std::string> argv = {
      java,
      "-XX:+UseParallelGC",
      "-XX:TieredStopAtLevel=1",
      "-Xmx1g",
      "-Xss16m",
      absl::StrCat("-Djava.io.tmpdir=", work, "/tmp"),
      "-cp",
      absl::StrJoin(classpath, ":"),
      "tlc2.TLC",
      "-deadlock",
      "-workers",
      "1",
      "-coverage",
      "60",
      "-cleanup",
      "-metadir",
      absl::StrCat(tlc, "/states-", safe_name),
      "-config",
      absl::StrCat(file.module, ".cfg"),
      file.module};
  std::vector<std::pair<std::string, std::string>> environment = {
      {"DCFS_TRACE", path},
      {"DCFS_TRACE_LOCK", options.lock ? "true" : "false"}};
  dcfs::ProgramSetting setting = {.directory = tlc, .environment = environment};
  ASSIGN_OR_RETURN(
      dcfs::ProgramRun run,
      dcfs::RunProgram(java, argv, dcfs::Capture::kOutput, setting));
  RETURN_IF_ERROR(dcfs::WriteStringToFile(
      absl::StrCat(tlc, "/", safe_name, ".out"), run.output));
  say->Say(
      tally->Add(file, dcfs::ShellExitStatus(run.wait_status), run.output));
  return absl::OkStatus();
}

// Runs the guest, if any, and checks the traces it wrote; whether the run
// passed.
absl::StatusOr<bool> Validate(const TraceValidateOptions &options,
                              std::string_view tmpdir,
                              std::string_view undeclared, Transcript *say) {
  if (tmpdir.empty()) {
    return dcfs::InvalidArgumentErrorBuilder() << "TEST_TMPDIR is not set";
  }
  ASSIGN_OR_RETURN(std::string cwd, dcfs::syscalls::getcwd());
  std::string work = absl::StrCat(tmpdir, "/trace");
  dcfs::RemoveAll(work);
  for (std::string_view dir : {"", "/traces", "/tlc", "/tmp"}) {
    RETURN_IF_ERROR(dcfs::syscalls::mkdir(absl::StrCat(work, dir), kPrivate));
  }
  bool failed = false;
  ASSIGN_OR_RETURN(
      std::string serial,
      SerialLog(options, cwd, undeclared.empty() ? tmpdir : undeclared, say,
                &failed));
  if (failed) return false;

  dcfs::TraceSplit split = dcfs::SplitTraces(serial);
  say->Say(absl::StrCat(dcfs::kTraceValidateName, split.trace_line_count,
                        " trace lines\n"));
  say->Say(absl::StrCat(dcfs::kTraceValidateName, split.reval_line_count,
                        " file trace lines\n"));
  say->Say(absl::StrCat(dcfs::kTraceValidateName, split.life_line_count,
                        " nodeid trace lines\n"));
  say->Say(absl::StrCat(dcfs::kTraceValidateName, split.ident_line_count,
                        " identity trace lines\n"));
  RETURN_IF_ERROR(Stage(options, absl::StrCat(work, "/tlc")));

  ASSIGN_OR_RETURN(TraceTally tally, TraceTally::Create(options.reject_trace,
                                                        options.reject_event));
  // Measured for the table's reader only, as the guest's time.
  const absl::Time tlc_start = absl::Now();
  for (const TraceFile &file : split.files) {
    if (absl::c_count(file.contents, '\n') < 2) {
      say->Say(tally.Add(file, 0, ""));
      continue;
    }
    RETURN_IF_ERROR(CheckOne(options, cwd, work, file, &tally, say));
  }
  say->Say(absl::StrCat(dcfs::kTraceValidateName, "TLC on ",
                        split.files.size(), " traces took ",
                        absl::ToInt64Seconds(absl::Now() - tlc_start),
                        " s of wall time\n"));

  std::string root_contents;
  std::string root_name = dcfs::RootFileName(options.root);
  for (const TraceFile &file : split.files) {
    if (!options.root.empty() && file.name == root_name) {
      root_contents = file.contents;
    }
  }
  dcfs::CutCheck cuts = dcfs::CheckCuts(split, options.allow_cuts, options.root,
                                        options.root_cuts, root_contents);
  say->Say(cuts.report);
  int bad_cuts = cuts.bad_cuts;
  if (!options.cut_list.empty()) {
    ASSIGN_OR_RETURN(std::string listed, dcfs::ReadFileToString(dcfs::Absolute(
                                             cwd, options.cut_list)));
    dcfs::CutCheck list =
        dcfs::CheckCutList(split, options.cut_list_suite, listed);
    say->Say(list.report);
    bad_cuts += list.bad_cuts;
  }
  say->Say(tally.Summary());
  say->Say(tally.Table(split));
  std::string verdict;
  bool passed = tally.Passed(bad_cuts, &verdict);
  say->Say(verdict);
  return passed;
}

// The validation, then the check of a test that expects it to fail.
absl::StatusOr<int> Run() {
  ASSIGN_OR_RETURN(std::string environment,
                   dcfs::ReadFileToString("/proc/self/environ"));
  std::string path =
      dcfs::EnvironmentValue(environment, "DCFS_TRACE_VALIDATE_OPTIONS");
  if (path.empty()) {
    return dcfs::InvalidArgumentErrorBuilder()
           << "DCFS_TRACE_VALIDATE_OPTIONS names no options file";
  }
  ASSIGN_OR_RETURN(std::string text, dcfs::ReadFileToString(path));
  ASSIGN_OR_RETURN(TraceValidateOptions options,
                   dcfs::ParseTraceValidateOptions(text));
  ASSIGN_OR_RETURN(std::unique_ptr<RE2> expected,
                   dcfs::CompilePattern(options.expect_failure));
  Transcript say;
  ASSIGN_OR_RETURN(
      bool passed,
      Validate(
          options, dcfs::EnvironmentValue(environment, "TEST_TMPDIR"),
          dcfs::EnvironmentValue(environment, "TEST_UNDECLARED_OUTPUTS_DIR"),
          &say));
  if (options.expect_failure.empty()) return passed ? 0 : 1;
  // The validator itself must fail, saying why (a check of the validator's own
  // rules, e.g. the root check).
  if (passed) {
    absl::PrintF("FAIL: the validator passed\n");
    return 1;
  }
  if (!dcfs::AnyLineMatches(say.text(), *expected)) {
    absl::PrintF("FAIL: the validator failed, but not with: %s\n",
                 options.expect_failure);
    return 1;
  }
  absl::PrintF("PASS: the validator failed as expected\n");
  return 0;
}

}  // namespace

int main() {
  absl::StatusOr<int> code = Run();
  if (!code.ok()) {
    absl::FPrintF(stderr, "trace_validate: %s\n", code.status().ToString());
    return 2;
  }
  return *code;
}
