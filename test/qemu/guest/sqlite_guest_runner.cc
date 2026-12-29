// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/sqlite_guest_runner.h"

// include-cleaner attributes CLOCK_MONOTONIC to this header, not <ctime>.
#include <bits/time.h>
#include <sched.h>
// include-cleaner looks for stderr in <stdio.h>, not <cstdio>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdio.h>
// include-cleaner looks for WIFSIGNALED, WTERMSIG and WEXITSTATUS in
// <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <stdlib.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_RDONLY)
#include <sys/types.h>

#include <cstdint>
#include <ctime>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/files.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/sqlite_verdict.h"

namespace dcfs {
namespace {

// Where //test/qemu:sqlite_rootfs is mounted read-only.
constexpr std::string_view kRoot = "/sqlite_root";

// guest/init creates the mount point and /cache.
constexpr std::string_view kMnt = "/mnt";

TestfixtureExit ExitOf(int wait_status) {
  if (WIFSIGNALED(wait_status)) {
    return {.kind = TestfixtureExit::Kind::kSignaled,
            .code = WTERMSIG(wait_status)};
  }
  return {.kind = TestfixtureExit::Kind::kExited,
          .code = WEXITSTATUS(wait_status)};
}

std::string NativeDir() { return absl::StrCat(TestTmp(), "/native"); }

std::string ServedDir(std::string_view file) {
  return absl::StrCat(TestTmp(), "/served-", file);
}

absl::Status RunChildInPidNamespace(
    std::string_view testfixture, const std::vector<std::string> &argv,
    std::string_view dir,
    const std::vector<std::pair<std::string, std::string>> &environment,
    std::string_view out_path, std::string_view status_path) {
  RETURN_IF_ERROR(syscalls::unshare(CLONE_NEWPID));
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram(testfixture, argv, Capture::kStdout,
                              {.directory = dir, .environment = environment}));
  RETURN_IF_ERROR(WriteFile(out_path, run.output));
  return WriteFile(status_path, absl::StrCat(run.wait_status));
}

// Runs `testfixture` as PID 1 of a fresh PID namespace so that when it exits
// the kernel synchronously reaps every helper subprocess (such as walro2.test's
// concurrent testfixture child) before RunFile returns and dcfs unmounts /mnt.
absl::StatusOr<ProgramRun> RunInPidNamespace(
    std::string_view testfixture, const std::vector<std::string> &argv,
    std::string_view dir,
    const std::vector<std::pair<std::string, std::string>> &environment,
    std::string_view tag, std::string_view file) {
  std::string out_path = absl::StrCat(TestTmp(), "/out-", tag, "-", file);
  std::string status_path = absl::StrCat(out_path, ".status");
  std::string err_path = absl::StrCat(out_path, ".err");
  // Non-zero exit statuses of the helper child on error: 1 when it wrote the
  // error to err_path, 2 when writing err_path itself failed.
  constexpr int kHelperFailed = 1;
  constexpr int kHelperWriteFailed = 2;
  ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
  if (pid == 0) {
    absl::Status status = RunChildInPidNamespace(
        testfixture, argv, dir, environment, out_path, status_path);
    if (!status.ok()) {
      absl::Status wrote = WriteFile(err_path, status.ToString());
      if (!wrote.ok()) {
        absl::FPrintF(stderr, "sqlite_guest_runner: %s (%s)\n",
                      status.ToString(), wrote.ToString());
        syscalls::_exit(kHelperWriteFailed);
      }
      syscalls::_exit(kHelperFailed);
    }
    syscalls::_exit(0);
  }
  int child_status = 0;
  RETURN_IF_ERROR(syscalls::waitpid(pid, &child_status, 0).status());
  if (!WIFEXITED(child_status) || WEXITSTATUS(child_status) != 0) {
    absl::StatusOr<std::string> err = ReadFileToString(err_path);
    return bedrock::InternalErrorBuilder()
           << "pid-namespace helper for " << file << " ended with wait_status "
           << child_status << ": "
           << (err.ok() ? *err : err.status().ToString());
  }
  ASSIGN_OR_RETURN(std::string output, ReadFileToString(out_path));
  ASSIGN_OR_RETURN(std::string status_text, ReadFileToString(status_path));
  int wait_status = 0;
  if (!absl::SimpleAtoi(status_text, &wait_status)) {
    return bedrock::InternalErrorBuilder()
           << "unparseable wait_status: " << status_text;
  }
  return ProgramRun{.wait_status = wait_status, .output = std::move(output)};
}

absl::StatusOr<SqliteFileRun> RunFile(std::string_view tag,
                                      std::string_view dir,
                                      std::string_view file) {
  RETURN_IF_ERROR(Mkdir(dir));
  std::string testfixture = absl::StrCat(kRoot, "/sqlite/testfixture");
  // Seed Tcl's rand() identically for native and dcfs so randomized tests
  // (such as crash.test's crash-4.* loop) run the exact same subtests on both
  // sides; testfixture and tester.tcl have no --seed flag (src/tclsqlite.c).
  std::string entry_path = absl::StrCat(TestTmp(), "/entry-", tag, "-", file);
  RETURN_IF_ERROR(WriteFile(
      entry_path,
      absl::StrCat("expr {srand(1)}\nset argv0 {", kRoot, "/sqlite/test/", file,
                   "}\nset argv {}\nsource $argv0\n")));
  std::vector<std::string> argv = {testfixture, entry_path};
  // Tcl looks at /usr/lib/tcl8.6 by default; the rootfs is mounted at kRoot.
  std::vector<std::pair<std::string, std::string>> environment = {
      {"TCL_LIBRARY", absl::StrCat(kRoot, "/usr/lib/tcl8.6")}};
  ASSIGN_OR_RETURN(struct timespec before,
                   syscalls::clock_gettime(CLOCK_MONOTONIC));
  ASSIGN_OR_RETURN(ProgramRun run, RunInPidNamespace(testfixture, argv, dir,
                                                     environment, tag, file));
  ASSIGN_OR_RETURN(struct timespec after,
                   syscalls::clock_gettime(CLOCK_MONOTONIC));
  // 1 s is 1e9 ns (time.h timespec unit).
  constexpr int64_t kNanosPerSecond = 1000000000;
  int64_t nanos = (kNanosPerSecond * (after.tv_sec - before.tv_sec)) +
                  (after.tv_nsec - before.tv_nsec);
  return SqliteFileRun{
      .result = ParseTestfixtureOutput(run.output, ExitOf(run.wait_status)),
      .seconds = static_cast<double>(nanos) / kNanosPerSecond};
}

}  // namespace

absl::StatusOr<std::optional<std::string>> SqliteCmdlineValue(
    std::string_view name) {
  ASSIGN_OR_RETURN(std::string cmdline, ReadFileToString("/proc/cmdline"));
  std::string prefix = absl::StrCat(name, "=");
  for (std::string_view word :
       absl::StrSplit(cmdline, absl::ByAnyChar(" \n"), absl::SkipEmpty())) {
    if (absl::StartsWith(word, prefix)) {
      return std::string(word.substr(prefix.size()));
    }
  }
  return std::nullopt;
}

absl::Status PrepareSqliteGuest() {
  ASSIGN_OR_RETURN(std::optional<std::string> device,
                   SqliteCmdlineValue("dcfs_rootfs"));
  if (!device) {
    return bedrock::FailedPreconditionErrorBuilder()
           << "no dcfs_rootfs= on the kernel command line: the target has no "
              "rootfs";
  }
  RETURN_IF_ERROR(Mkdir(kRoot));
  RETURN_IF_ERROR(
      BackingMount(device->c_str(), kRoot, "ext4", MS_RDONLY, nullptr));
  return Mkdir(NativeDir());
}

std::string_view SqliteVerdictName(Verdict verdict) {
  switch (verdict) {
    case Verdict::kSame:
      return "same";
    case Verdict::kSameUnlisted:
      return "same-unlisted";
    case Verdict::kDcfsFailure:
      return "dcfs-failure";
    case Verdict::kNoAnswer:
      return "no-answer";
  }
}

absl::StatusOr<SqliteComparison> RunSqliteComparison(std::string_view file) {
  ASSIGN_OR_RETURN(
      SqliteFileRun native,
      RunFile("native", absl::StrCat(NativeDir(), "/", file), file));
  // Each file gets a fresh mount so daemon_log is scoped to this file alone.
  RETURN_IF_ERROR(Mkdir(ServedDir(file)));
  ASSIGN_OR_RETURN(
      std::unique_ptr<DaemonMount> mount,
      StartDcfsMount({.source = ServedDir(file),
                      .mountpoint = std::string(kMnt),
                      .cache_db = absl::StrCat("/cache/", file, ".db")}));
  ASSIGN_OR_RETURN(SqliteFileRun dcfs,
                   RunFile("dcfs", absl::StrCat(kMnt, "/", file), file));
  RETURN_IF_ERROR(mount->Unmount());
  ASSIGN_OR_RETURN(std::string log, mount->Log());
  Verdict verdict = Judge(native.result, dcfs.result,
                          /*known_backing_failures=*/{});
  absl::PrintF(
      "SQLITE-SUMMARY file=%s native_seconds=%.1f dcfs_seconds=%s "
      "verdict=%s\n",
      file, native.seconds, absl::StrFormat("%.1f", dcfs.seconds),
      SqliteVerdictName(verdict));
  return SqliteComparison{.native = std::move(native),
                          .dcfs = std::move(dcfs),
                          .daemon_log = std::move(log),
                          .verdict = verdict};
}

std::string FormatSqliteComparisonFailure(std::string_view file,
                                          const SqliteComparison &comparison) {
  return absl::StrCat(
      file, ": ", SqliteVerdictName(comparison.verdict), ": native ",
      comparison.native.result.errors, " errors of ",
      comparison.native.result.tests_run,
      " tests (exit=", static_cast<int>(comparison.native.result.exit.kind),
      ":", comparison.native.result.exit.code, ", failed=[",
      absl::StrJoin(comparison.native.result.failed_names, ", "), "]), dcfs ",
      comparison.dcfs.result.errors, " errors of ",
      comparison.dcfs.result.tests_run,
      " tests (exit=", static_cast<int>(comparison.dcfs.result.exit.kind), ":",
      comparison.dcfs.result.exit.code, ", failed=[",
      absl::StrJoin(comparison.dcfs.result.failed_names, ", "),
      "]); the daemon's log:\n", comparison.daemon_log);
}

}  // namespace dcfs
