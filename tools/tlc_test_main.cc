// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The program of every tlc_test (third_party/tlaplus/tlc.bzl): runs TLC on one
// specification and checks its outcome against the expected one
// (tools/tlc_test_runner.h). The rule names the options file in
// $DCFS_TLC_TEST_OPTIONS. The exit code is 0 for a pass, 1 for a failure and 2
// when TLC could not be run.
#include <sched.h>
// WIFSIGNALED and the others: misc-include-cleaner attributes the POSIX macros
// to this C header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>

#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/files.h"
#include "tools/script_test.h"
#include "tools/tlc_test_runner.h"

namespace {

constexpr int kFailed = 1;
constexpr int kNoVerdict = 2;

// The value of the environment variable `name`, which must be set.
absl::StatusOr<std::string> Variable(std::string_view name) {
  std::string value = dcfs::ScriptEnv(name);
  if (value.empty()) {
    return dcfs::InvalidArgumentErrorBuilder() << name << " is not set";
  }
  return value;
}

// The status `wait_status` stands for as a shell reports it: the exit status,
// or 128 plus the signal that ended the child.
int ShellStatus(int wait_status) {
  constexpr int kSignalExit = 128;
  return WIFSIGNALED(wait_status) ? kSignalExit + WTERMSIG(wait_status)
                                  : WEXITSTATUS(wait_status);
}

// Runs `argv` in `work`. Its output is also printed as it comes, so that the
// test's log has it even if Bazel ends the test at its timeout.
absl::StatusOr<dcfs::ProgramRun> RunTlc(const std::vector<std::string> &argv,
                                        std::string_view work,
                                        const std::string &tmp) {
  std::vector<std::pair<std::string, std::string>> environment = {
      {"TMPDIR", tmp}};
  // A failure to print stays in the stream, for the ferror below.
  auto print = [](std::string_view piece) {
    absl::PrintF("%s", piece);
    static_cast<void>(std::fflush(stdout));
  };
  absl::StatusOr<dcfs::ProgramRun> run = dcfs::RunProgram(
      argv.front(), argv, dcfs::Capture::kOutput,
      {.directory = work, .environment = environment, .on_output = print});
  if (std::ferror(stdout) != 0) {
    return dcfs::InternalErrorBuilder() << "cannot print TLC's output";
  }
  return run;
}

// An empty directory at `path`.
absl::Status NewDirectory(std::string_view path) {
  dcfs::RemoveAll(path);
  return dcfs::MakeDirectory(path);
}

absl::StatusOr<dcfs::TlcVerdict> Run() {
  ASSIGN_OR_RETURN(std::string options_path, Variable("DCFS_TLC_TEST_OPTIONS"));
  ASSIGN_OR_RETURN(std::string scratch, Variable("TEST_TMPDIR"));
  ASSIGN_OR_RETURN(std::string text, dcfs::ReadFileToString(options_path));
  ASSIGN_OR_RETURN(dcfs::TlcTestOptions options,
                   dcfs::ParseTlcTestOptions(text));
  ASSIGN_OR_RETURN(std::string root, dcfs::syscalls::getcwd());
  // TLC writes its state files and trace-explorer specs next to the modules:
  // it works on a copy. Its other temporary files (TLC.tla) go to a directory
  // of the test's own too, since tests run at the same time.
  std::string work = absl::StrCat(scratch, "/tlc");
  std::string tmp = absl::StrCat(scratch, "/tmp");
  RETURN_IF_ERROR(NewDirectory(work));
  RETURN_IF_ERROR(NewDirectory(tmp));
  ASSIGN_OR_RETURN(auto inputs, dcfs::TlcInputs(options));
  for (const auto &[name, path] : inputs) {
    ASSIGN_OR_RETURN(std::string contents, dcfs::ReadFileToString(path));
    RETURN_IF_ERROR(
        dcfs::WriteStringToFile(absl::StrCat(work, "/", name), contents));
  }
  std::string coverage;
  if (!options.coverage.empty()) {
    ASSIGN_OR_RETURN(coverage, dcfs::ReadFileToString(options.coverage));
  }
  ASSIGN_OR_RETURN(cpu_set_t cpus, dcfs::syscalls::sched_getaffinity(0));
  ASSIGN_OR_RETURN(
      dcfs::ProgramRun run,
      RunTlc(dcfs::TlcArgv(options, root, work, tmp, CPU_COUNT(&cpus)), work,
             tmp));
  return dcfs::JudgeTlc(options, ShellStatus(run.wait_status), run.output,
                        coverage);
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main() {
  absl::StatusOr<dcfs::TlcVerdict> verdict = Run();
  if (!verdict.ok()) {
    absl::FPrintF(stderr, "tlc_test: %s\n", verdict.status().ToString());
    return kNoVerdict;
  }
  absl::PrintF("%s", verdict->report);
  return verdict->passed ? 0 : kFailed;
}
