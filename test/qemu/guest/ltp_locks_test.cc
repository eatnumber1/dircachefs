// SPDX-License-Identifier: MIT
// The LTP lock cases (F1131) against dcfs: every case binary the BUILD
// ships at /test/data (the 29 lock cases of the MAP table that
// third_party/ltp/BUILD.ltp builds; what each asserts is the MAP in
// third_party/ltp/README.md) runs once, in its own directory on the dcfs
// mount, and reports one line: "ltp: NAME pass|fail|skip SECONDS", SECONDS
// the guest's CLOCK_MONOTONIC time around the run.
//
// The verdicts are recorded, never judged (F1131's catalogue is the
// foreman's to make): an LTP failure is a line in this log. The test itself
// fails only on a harness of its own that is broken -- no dcfs mount, a case
// binary missing or not executable in the guest (the same absence
// //test/qemu:ltp_locks_initramfs_test fails on from the built initramfs),
// a case that could not be run, or one that produced no verdict.

#include <fcntl.h>
#include <sys/stat.h>

#include "test/qemu/guest/guest.h"
// WIFEXITED, WEXITSTATUS, WIFSIGNALED and WTERMSIG: misc-include-cleaner
// attributes the POSIX macros to this C header (docs/style.md, "A POSIX
// macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>
// include-cleaner attributes CLOCK_MONOTONIC to this header, not <ctime>.
#include <bits/time.h>

#include <cstdint>
#include <ctime>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// Where guest/init puts a unit test's data files (qemu_cc_test's data=): the
// case binaries, and -- dcfs = True -- the dcfs binary beside them.
constexpr std::string_view kDataDir = "/test/data";

// The child's PATH: the guest's own commands (busybox's applets in /bin).
// fcntl07's verify_cloexec self-execs by name, but it is out of scope and
// not shipped (third_party/ltp/README.md, "Guest case PATH"). The runner
// starts the shipped lock cases by absolute path, not through PATH.
constexpr std::string_view kCasePath = "/bin:/sbin:/usr/bin:/usr/sbin";

// The exit status of an LTP test is its worst result (LTP 20260930 include/
// tst_res_flags.h, enum tst_res_flags: TPASS 0, TFAIL 1, TCONF 32; TBROK 2,
// a broken setup, fails the test like TFAIL does).
constexpr int kLtpPass = 0;
constexpr int kLtpTconf = 32;

// The tail of a failing case's output, for triage from the serial log
// (guest/xfstests.sh report_failure prints 40 lines the same way).
constexpr int kFailOutputLines = 40;

// A case binary's name, as LTP names the tests: "fcntl" or "flock" and two
// digits (third_party/ltp/BUILD.ltp's _FCNTL_TESTS and _FLOCK_TESTS). The
// dcfs binary beside them does not match.
bool IsCaseName(std::string_view name) {
  std::string_view rest = name;
  if (!(absl::ConsumePrefix(&rest, "fcntl") ||
        absl::ConsumePrefix(&rest, "flock"))) {
    return false;
  }
  return rest.size() == 2 && absl::ascii_isdigit(rest[0]) &&
         absl::ascii_isdigit(rest[1]);
}

enum class Verdict { kPass, kFail, kSkip };

std::string_view VerdictWord(Verdict verdict) {
  switch (verdict) {
    case Verdict::kPass:
      return "pass";
    case Verdict::kFail:
      return "fail";
    case Verdict::kSkip:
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

// What one case did: its verdict, the guest's time around it, and its
// output. `reason` is a skip's TCONF reason (empty when the output named
// none) or how a failure ended ("exited 2", "was killed by signal 9").
struct CaseResult {
  Verdict verdict = Verdict::kPass;
  double seconds = 0.0;
  std::string reason;
  std::string output;
};

// Runs the case binary `name` once, in `dir`: its working directory and its
// TMPDIR, both on the dcfs mount. LTP creates its files in the working
// directory or, through tst_tmpdir's mkdtemp, under $TMPDIR (LTP 20260930
// lib/tst_tmpdir.c, tst_get_tmpdir_root and tst_tmpdir); both are `dir`.
absl::StatusOr<CaseResult> RunCase(std::string_view name,
                                   std::string_view dir) {
  std::vector<std::pair<std::string, std::string>> environment = {
      {"TMPDIR", std::string(dir)}, {"PATH", std::string(kCasePath)}};
  std::vector<std::string> argv = {std::string(name)};
  std::string directory = std::string(dir);
  ProgramSetting setting = {
      .directory = directory,
      .environment = environment,
  };
  ASSIGN_OR_RETURN(struct timespec before,
                   syscalls::clock_gettime(CLOCK_MONOTONIC));
  ASSIGN_OR_RETURN(ProgramRun run, RunProgram(absl::StrCat(kDataDir, "/", name),
                                              argv, Capture::kOutput, setting));
  ASSIGN_OR_RETURN(struct timespec after,
                   syscalls::clock_gettime(CLOCK_MONOTONIC));

  // 1 s is 1e9 ns (time.h's timespec unit).
  constexpr int64_t kNanosPerSecond = 1000000000;
  int64_t nanos = (kNanosPerSecond * (after.tv_sec - before.tv_sec)) +
                  (after.tv_nsec - before.tv_nsec);

  CaseResult result;
  result.seconds = static_cast<double>(nanos) / kNanosPerSecond;
  result.output = std::move(run.output);
  if (WIFEXITED(run.wait_status)) {
    int status = WEXITSTATUS(run.wait_status);
    switch (status) {
      case kLtpPass:
        result.verdict = Verdict::kPass;
        break;
      case kLtpTconf:
        result.verdict = Verdict::kSkip;
        result.reason = SkipReason(result.output);
        break;
      default:
        result.verdict = Verdict::kFail;
        result.reason = absl::StrCat("exited ", status);
        break;
    }
  } else if (WIFSIGNALED(run.wait_status)) {
    result.verdict = Verdict::kFail;
    result.reason =
        absl::StrCat("was killed by signal ", WTERMSIG(run.wait_status));
  } else {
    result.verdict = Verdict::kFail;
    result.reason = absl::StrCat("wait status ", run.wait_status);
  }
  return result;
}

// The verdict line of one case, and, for a failure, how it ended and the
// tail of its output (examples copied from
// docs/plan/notes/F1131/captures/ltp-locks-guest-green-at-c40462f65.log):
//
//   ltp: fcntl05 pass 0.0
//   ltp: fcntl18 fail 0.0
//   ltp: fcntl18 exited 5:
//     | fcntl18     0  TINFO  :  Enter block 1
void PrintResult(std::string_view name, const CaseResult &result) {
  if (result.verdict == Verdict::kSkip && result.reason.empty()) {
    absl::PrintF(
        "ltp: %s skip %.1f (exit %d, the output named no TCONF "
        "reason)\n",
        name, result.seconds, kLtpTconf);
    return;
  }
  if (result.verdict == Verdict::kSkip) {
    absl::PrintF("ltp: %s skip %.1f TCONF: %s\n", name, result.seconds,
                 result.reason);
    return;
  }
  absl::PrintF("ltp: %s %s %.1f\n", name, VerdictWord(result.verdict),
               result.seconds);
  if (result.verdict == Verdict::kFail) {
    absl::PrintF("ltp: %s %s:\n%s", name, result.reason,
                 FailOutput(result.output));
  }
}

// How the run went, one line of the summary each.
struct CaseCounts {
  int ran = 0;
  int pass = 0;
  int fail = 0;
  int skip = 0;
  double seconds = 0.0;
};

// Runs every case in `cases`, in LTP's name order, each in its own directory
// under the mount point `mountpoint`, and prints its verdict line. A case
// that could not be run (its directory, its binary, the run itself) is an
// ADD_FAILURE here and no verdict, which the caller reports.
absl::StatusOr<CaseCounts> RunAll(const std::vector<std::string> &cases,
                                  std::string_view mountpoint) {
  CaseCounts counts;
  for (const std::string &name : cases) {
    std::string dir = absl::StrCat(mountpoint, "/", name);
    if (absl::Status st = Mkdir(dir); !st.ok()) {
      ADD_FAILURE() << name << ": its directory on the mount: " << st;
      continue;
    }
    // A case binary that is missing or not executable is a broken harness,
    // not a verdict: the absence ltp_locks_initramfs_test fails on from the
    // built initramfs, seen here from the guest.
    absl::StatusOr<struct stat> binary =
        syscalls::stat(absl::StrCat(kDataDir, "/", name));
    if (!binary.ok() || !S_ISREG(binary->st_mode) ||
        (binary->st_mode & (S_IXUSR | S_IXGRP | S_IXOTH)) == 0) {
      ADD_FAILURE() << name << ": not an executable in " << kDataDir;
      continue;
    }
    absl::StatusOr<CaseResult> result = RunCase(name, dir);
    if (!result.ok()) {
      ADD_FAILURE() << name << ": " << result.status();
      continue;
    }
    ++counts.ran;
    counts.seconds += result->seconds;
    switch (result->verdict) {
      case Verdict::kPass:
        ++counts.pass;
        break;
      case Verdict::kFail:
        ++counts.fail;
        break;
      case Verdict::kSkip:
        ++counts.skip;
        break;
    }
    PrintResult(name, *result);
  }
  return counts;
}

// Every lock case, once, through the mount, then the summary (copied from
// docs/plan/notes/F1131/captures/ltp-locks-guest-green-at-c40462f65.log):
//
//   ltp: SUMMARY cases=29 pass=28 fail=1 skip=0 seconds=22.0
TEST(LtpLocks, EveryLockCaseRunsOnceOnTheDcfsMount) {
  // The source directory on the guest's ext4 disk (guest/init mounts the
  // first disks= entry, vdb, at TEST_TMPDIR), the cache database on tmpfs
  // and the mount point, as DcfsMountTest's NewSpec makes them
  // (test/qemu/guest/guest_test.cc).
  MountSpec spec = {.source = absl::StrCat(TestTmp(), "/ltp-src"),
                    .mountpoint = "/mnt/ltp-locks",
                    .cache_db = "/tmp/ltp-locks-cache/db"};
  ASSERT_THAT(Mkdir(spec.source), IsOk());
  ASSERT_THAT(Mkdir(spec.mountpoint), IsOk());
  ASSERT_THAT(Mkdir("/tmp/ltp-locks-cache"), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DcfsMount> mount,
                       DcfsMount::Start(spec));

  // The cases: the case binaries the BUILD ships beside the dcfs binary, in
  // LTP's own name order (ListDirectory sorts).
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> entries,
                       testonly::ListDirectory(kDataDir));
  std::vector<std::string> cases;
  for (const std::string &entry : entries) {
    if (IsCaseName(entry)) cases.push_back(entry);
  }
  ASSERT_FALSE(cases.empty())
      << "no LTP lock case binary in " << kDataDir
      << "; the BUILD must ship LTP_LOCK_TESTS beside the dcfs binary";

  ASSERT_OK_AND_ASSIGN(CaseCounts counts, RunAll(cases, spec.mountpoint));
  EXPECT_EQ(counts.ran, cases.size())
      << "a case that produced no verdict: a harness of the runner broke";
  absl::PrintF("ltp: SUMMARY cases=%d pass=%d fail=%d skip=%d seconds=%.1f\n",
               cases.size(), counts.pass, counts.fail, counts.skip,
               counts.seconds);

  // What dcfs logged for the whole run: its out-of-band warnings (backing.cc's
  // ReconcileAttrs and VerifyBackingIdentity) would each be a false positive
  // of its own detection -- nothing here reaches the backing file system
  // except through the mount. Recorded with the verdicts, not judged.
  if (absl::StatusOr<std::string> daemon_log = mount->Log(); daemon_log.ok()) {
    int out_of_band = 0;
    for (std::string_view line : absl::StrSplit(*daemon_log, '\n')) {
      if (absl::StrContains(line, "out-of-band")) ++out_of_band;
    }
    absl::PrintF("ltp: dcfs out-of-band warnings: %d\n", out_of_band);
  } else {
    absl::PrintF("ltp: dcfs log unreadable: %s\n",
                 daemon_log.status().ToString());
  }
  EXPECT_THAT(mount->Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
