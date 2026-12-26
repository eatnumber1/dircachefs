// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/ltp.h"

// include-cleaner attributes S_IXUSR, S_IXGRP and S_IXOTH to this header,
// not <sys/stat.h>.
#include <fcntl.h>
#include <sys/stat.h>

// WIFEXITED, WEXITSTATUS, WIFSIGNALED and WTERMSIG: misc-include-cleaner
// attributes the POSIX macros to this C header (docs/style.md, "A POSIX
// macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>
// include-cleaner attributes CLOCK_MONOTONIC to this header, not <ctime>.
#include <bits/time.h>

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "test/qemu/ltp_case_name.h"

namespace dcfs {
namespace {

// A case's PATH: the guest's own commands (busybox's applets in /bin). A case
// that starts itself by name, as fcntl07 does, would not find itself
// (third_party/ltp/README.md, "Guest case PATH").
constexpr std::string_view kCasePath = "/bin:/sbin:/usr/bin:/usr/sbin";

// LTP kills a test that runs longer than a bound of its own, multiplied by
// $LTP_TIMEOUT_MUL (LTP 20260930 lib/tst_test.c). A sanitizer build of the
// file system is slow enough to reach it. The guest test's own time limit is
// what ends a case that hangs.
constexpr std::string_view kTimeoutMultiplier = "20";

// The exit status of an LTP test is its worst result (LTP 20260930 include/
// tst_res_flags.h, enum tst_res_flags: TPASS 0, TFAIL 1, TCONF 32; TBROK 2,
// a broken setup, fails the test like TFAIL does).
constexpr int kLtpPass = 0;
constexpr int kLtpTconf = 32;

// The tail of a failing case's output, for triage from the serial log
// (guest/dcfs_xfstests_main.cc prints 40 lines of the log the same way).
constexpr int kFailOutputLines = 40;

std::string_view VerdictWord(LtpVerdict verdict) {
  switch (verdict) {
    case LtpVerdict::kPass:
      return "pass";
    case LtpVerdict::kFail:
      return "fail";
    case LtpVerdict::kSkip:
      return "skip";
  }
}

// The reason of a skip: the first TCONF line of the case's output without
// its prefix (LTP prints "<test> <n> TCONF: <reason>", the old API
// "<test> <n> TCONF : <reason>"), or empty when the output names none.
std::string SkipReason(std::string_view output) {
  constexpr std::string_view kMarker = "TCONF";
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    size_t at = line.find(kMarker);
    if (at == std::string_view::npos) continue;
    std::string_view reason = line.substr(at + kMarker.size());
    absl::ConsumePrefix(&reason, " ");
    absl::ConsumePrefix(&reason, ":");
    absl::ConsumePrefix(&reason, " ");
    if (!reason.empty()) return std::string(reason);
  }
  return "";
}

// The last kFailOutputLines lines of a case's output, each prefixed with
// "  | ", for the serial log.
std::string FailOutput(std::string_view output) {
  std::vector<std::string> lines = absl::StrSplit(output, '\n');
  while (!lines.empty() && lines.back().empty()) lines.pop_back();
  size_t first =
      lines.size() > kFailOutputLines ? lines.size() - kFailOutputLines : 0;
  std::string tail;
  for (size_t i = first; i < lines.size(); ++i) {
    absl::StrAppendFormat(&tail, "  | %s\n", lines[i]);
  }
  return tail;
}

// Runs the case at `program` once, in `dir`: its working directory and its
// TMPDIR. LTP creates its files in the working directory or, through
// tst_tmpdir's mkdtemp, under $TMPDIR (LTP 20260930 lib/tst_tmpdir.c,
// tst_get_tmpdir_root and tst_tmpdir).
absl::StatusOr<LtpResult> RunCase(const std::string &program,
                                  std::string_view name, std::string_view dir) {
  // RunProgram says of a program it cannot start only that it exited 127,
  // which is not a verdict.
  ASSIGN_OR_RETURN(struct stat binary, syscalls::stat(program));
  if (!S_ISREG(binary.st_mode) ||
      (binary.st_mode & (S_IXUSR | S_IXGRP | S_IXOTH)) == 0) {
    return FailedPreconditionErrorBuilder() << program << ": not executable";
  }
  std::vector<std::pair<std::string, std::string>> environment = {
      {"TMPDIR", std::string(dir)},
      {"PATH", std::string(kCasePath)},
      {"LTP_TIMEOUT_MUL", std::string(kTimeoutMultiplier)}};
  std::vector<std::string> argv = {std::string(name)};
  std::string directory = std::string(dir);
  ProgramSetting setting = {
      .directory = directory,
      .environment = environment,
  };
  ASSIGN_OR_RETURN(struct timespec before,
                   syscalls::clock_gettime(CLOCK_MONOTONIC));
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram(program, argv, Capture::kOutput, setting));
  ASSIGN_OR_RETURN(struct timespec after,
                   syscalls::clock_gettime(CLOCK_MONOTONIC));

  // 1 s is 1e9 ns (time.h's timespec unit).
  constexpr int64_t kNanosPerSecond = 1000000000;
  int64_t nanos = (kNanosPerSecond * (after.tv_sec - before.tv_sec)) +
                  (after.tv_nsec - before.tv_nsec);

  LtpResult result;
  result.seconds = static_cast<double>(nanos) / kNanosPerSecond;
  result.output = std::move(run.output);
  if (WIFEXITED(run.wait_status)) {
    int status = WEXITSTATUS(run.wait_status);
    switch (status) {
      case kLtpPass:
        result.verdict = LtpVerdict::kPass;
        break;
      case kLtpTconf:
        result.verdict = LtpVerdict::kSkip;
        result.reason = SkipReason(result.output);
        break;
      default:
        result.verdict = LtpVerdict::kFail;
        result.reason = absl::StrCat("exited ", status);
        break;
    }
  } else if (WIFSIGNALED(run.wait_status)) {
    result.verdict = LtpVerdict::kFail;
    result.reason =
        absl::StrCat("was killed by signal ", WTERMSIG(run.wait_status));
  } else {
    result.verdict = LtpVerdict::kFail;
    result.reason = absl::StrCat("wait status ", run.wait_status);
  }
  return result;
}

// The verdict line of one case, and, for a failure, how it ended and the
// tail of its output (examples copied from
// docs/plan/notes/F1131/captures/ltp-guest-green-at-949f4039c.log):
//
//   ltp: fcntl05 pass 0.0
//   ltp: fcntl18 fail 0.0
//   ltp: fcntl18 exited 5:
//     | fcntl18     0  TINFO  :  Enter block 1
void PrintResult(std::string_view name, const LtpResult &result) {
  if (result.verdict == LtpVerdict::kSkip && result.reason.empty()) {
    absl::PrintF(
        "ltp: %s skip %.1f (exit %d, the output named no TCONF "
        "reason)\n",
        name, result.seconds, kLtpTconf);
    return;
  }
  if (result.verdict == LtpVerdict::kSkip) {
    absl::PrintF("ltp: %s skip %.1f TCONF: %s\n", name, result.seconds,
                 result.reason);
    return;
  }
  absl::PrintF("ltp: %s %s %.1f\n", name, VerdictWord(result.verdict),
               result.seconds);
  if (result.verdict == LtpVerdict::kFail) {
    absl::PrintF("ltp: %s %s:\n%s", name, result.reason,
                 FailOutput(result.output));
  }
}

}  // namespace

absl::StatusOr<std::vector<std::string>> LtpLockCases(
    const std::string &programs) {
  ASSIGN_OR_RETURN(std::vector<std::string> cases, ListDirectory(programs));
  std::erase_if(cases,
                [](std::string_view name) { return !IsLtpCaseName(name); });
  if (cases.empty()) {
    return NotFoundErrorBuilder() << "no LTP lock case in " << programs;
  }
  return cases;
}

absl::StatusOr<absl::btree_map<std::string, LtpResult>> RunLtp(
    std::string_view programs, std::span<const std::string> cases,
    std::string_view directory) {
  absl::btree_map<std::string, LtpResult> results;
  for (const std::string &name : cases) {
    std::string own = absl::StrCat(directory, "/", name);
    RETURN_IF_ERROR(syscalls::mkdir(own, 0755));
    ASSIGN_OR_RETURN(LtpResult result,
                     RunCase(absl::StrCat(programs, "/", name), name, own));
    PrintResult(name, result);
    results.emplace(name, std::move(result));
  }
  return results;
}

}  // namespace dcfs
