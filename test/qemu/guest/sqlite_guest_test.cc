// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// SQLite's own test files through dcfs and natively
// (docs/plan/notes/sqlite-testfixture-design-2026-10-31.md, "The production
// path", the guest test; the verdict is guest/sqlite_verdict.h). Each file
// runs with the testfixture of //test/qemu:sqlite_rootfs, once in a directory
// of the backing file system (native, the reference) and once in a directory
// of the dcfs mount, and Judge compares the two: a difference from native is
// a dcfs failure, no dcfs result is no answer, and neither is a pass. An
// error dcfs logs while it serves a file is a dcfs failure too, whatever
// SQLite noticed ("Main's rulings (c)" of the design note).

#include <stdlib.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_RDONLY)
#include <sys/wait.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/sqlite_verdict.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// Where the rootfs image (//test/qemu:sqlite_rootfs) is mounted: the
// testfixture, the test files and Tcl's library are read from there.
constexpr std::string_view kRoot = "/sqlite_root";

// guest/init made the mount point and the directory of the cache database.
constexpr std::string_view kMnt = "/mnt";

// The files this test runs: one of each kind the spec names, chosen by what
// each reaches in the guest. docs/plan/notes/sqlite-guest-files-2026-11-18.md
// has the `strace -f -c` of every candidate (run in a directory of an ext4
// disk of the unit-test guest) and the files left out: select1.test (1342
// fcntl, 826 pwrite64, 322 pread64), lock.test (318 fcntl, the most of the
// lock files) and journal2.test (894 pwrite64, 1185 pread64, 14 ftruncate, the
// only journal file that truncates).
std::vector<std::string> Files() {
  return {"select1.test", "lock.test", "journal2.test"};
}

// The kernel command line's word NAME=VALUE: its VALUE, or nothing if there is
// no such word.
absl::StatusOr<std::optional<std::string>> CmdlineValue(std::string_view name) {
  ASSIGN_OR_RETURN(std::string cmdline,
                   testonly::ReadFileToString("/proc/cmdline"));
  const std::string prefix = absl::StrCat(name, "=");
  for (std::string_view word :
       absl::StrSplit(cmdline, absl::ByAnyChar(" \n"), absl::SkipEmpty())) {
    if (absl::StartsWith(word, prefix)) {
      return std::string(word.substr(prefix.size()));
    }
  }
  return std::nullopt;
}

TEST(CmdlineValueTest, AbsentWordIsNoValueAndPresentWordHasOne) {
  // run-qemu.sh --rootfs puts dcfs_rootfs=DEVICE on the command line.
  ASSERT_OK_AND_ASSIGN(std::optional<std::string> absent,
                       CmdlineValue("dcfs_no_such_word"));
  EXPECT_EQ(absent, std::nullopt);
  ASSERT_OK_AND_ASSIGN(std::optional<std::string> rootfs,
                       CmdlineValue("dcfs_rootfs"));
  EXPECT_THAT(rootfs, ::testing::Optional(::testing::StartsWith("/dev/")));
}

// One testfixture run: what it printed and how it ended, and the wall seconds
// it took.
struct FileRun {
  TestfixtureResult result;
  double seconds = 0;
};

TestfixtureExit ExitOf(int wait_status) {
  if (WIFSIGNALED(wait_status)) {
    return {.kind = TestfixtureExit::Kind::kSignaled,
            .code = WTERMSIG(wait_status)};
  }
  return {.kind = TestfixtureExit::Kind::kExited,
          .code = WEXITSTATUS(wait_status)};
}

// Runs `testfixture FILE` with `dir` as its working directory: the directory
// the file's databases and journals are made in. Its stderr goes to the
// guest's console.
absl::StatusOr<FileRun> RunFile(std::string_view dir, std::string_view file) {
  RETURN_IF_ERROR(Mkdir(dir));
  const std::string testfixture = absl::StrCat(kRoot, "/sqlite/testfixture");
  const std::vector<std::string> argv = {
      testfixture, absl::StrCat(kRoot, "/sqlite/test/", file)};
  auto start = std::chrono::steady_clock::now();
  ASSIGN_OR_RETURN(
      ProgramRun run,
      RunProgram(testfixture, argv, Capture::kStdout, {.directory = dir}));
  std::chrono::duration<double> elapsed =
      std::chrono::steady_clock::now() - start;
  return FileRun{
      .result = ParseTestfixtureOutput(run.output, ExitOf(run.wait_status)),
      .seconds = elapsed.count()};
}

// The directory of the backing file system that the native runs use, and the
// one dcfs serves for `file` (on the test's disk, TEST_TMPDIR, so both are on
// one file system and neither is inside the other).
std::string NativeDir() { return absl::StrCat(TestTmp(), "/native"); }
std::string ServedDir(std::string_view file) {
  return absl::StrCat(TestTmp(), "/served-", file);
}

// Whether `line` starts with Abseil's error severity prefix `EMMDD `: the
// letter, four digits of the month and day, and a space. (guest/rename.sh and
// guest/rename_observer_test.cc test the letter alone, which a continuation
// line of a message can also start with.)
bool HasErrorPrefix(std::string_view line) {
  if (line.size() < 6 || line[0] != 'E' || line[5] != ' ') return false;
  return std::all_of(line.begin() + 1, line.begin() + 5,
                     [](char c) { return c >= '0' && c <= '9'; });
}

// The lines of the daemon's log that carry the error severity prefix.
std::vector<std::string> ErrorLines(std::string_view log) {
  std::vector<std::string> lines;
  for (std::string_view line : absl::StrSplit(log, '\n')) {
    if (HasErrorPrefix(line)) lines.emplace_back(line);
  }
  return lines;
}

TEST(ErrorLinesTest, FindsOnlyTheErrorSeverityLines) {
  EXPECT_THAT(ErrorLines("I1118 10:00:00.000001 7 a.cc:1] started\n"
                         "E1118 10:00:00.000002 7 a.cc:2] boom\n"
                         "W1118 10:00:00.000003 7 a.cc:3] slow\n"
                         "E1118 10:00:00.000004 7 a.cc:4] bang\n"),
              ::testing::ElementsAre("E1118 10:00:00.000002 7 a.cc:2] boom",
                                     "E1118 10:00:00.000004 7 a.cc:4] bang"));
}

TEST(ErrorLinesTest, AContinuationLineThatStartsWithEIsNotAnError) {
  EXPECT_THAT(ErrorLines("I1118 10:00:00.000001 7 a.cc:1] started\n"
                         "Error: not a log prefix\n"
                         "E boom\n"
                         "E11 18 x\n"),
              ::testing::IsEmpty());
}

// Mounts the rootfs image and points Tcl at its library.
absl::Status PrepareGuest() {
  ASSIGN_OR_RETURN(std::optional<std::string> device,
                   CmdlineValue("dcfs_rootfs"));
  if (!device) {
    return absl::FailedPreconditionError(
        "no dcfs_rootfs= on the kernel command line: the target has no "
        "rootfs");
  }
  RETURN_IF_ERROR(Mkdir(kRoot));
  RETURN_IF_ERROR(
      syscalls::mount(device->c_str(), kRoot, "ext4", MS_RDONLY, nullptr));
  // The library Tcl would find at /usr/lib/tcl8.6 in the image, as the image
  // is not the root here (tcl_library of mkxfstests_rootfs.py).
  if (::setenv("TCL_LIBRARY", absl::StrCat(kRoot, "/usr/lib/tcl8.6").c_str(),
               1) != 0) {
    return absl::InternalError("setenv TCL_LIBRARY failed");
  }
  return Mkdir(NativeDir());
}

const char *VerdictName(Verdict v) {
  switch (v) {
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

// The rootfs mount and TCL_LIBRARY only have to exist before the first file
// runs; no test reads them (docs/rules/style/suite-wide-test-state.md).
class SqliteGuestEnvironment : public ::testing::Environment {
 public:
  void SetUp() override { ASSERT_THAT(PrepareGuest(), IsOk()); }
};

::testing::Environment *const kEnvironment =
    ::testing::AddGlobalTestEnvironment(new SqliteGuestEnvironment);

class SqliteFileTest : public ::testing::TestWithParam<std::string> {};

TEST_P(SqliteFileTest, DcfsMatchesNative) {
  const std::string &file = GetParam();
  ASSERT_OK_AND_ASSIGN(FileRun native,
                       RunFile(absl::StrCat(NativeDir(), "/", file), file));
  // A mount of its own for each file: the log read below is this file's.
  ASSERT_THAT(Mkdir(ServedDir(file)), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DcfsMount> mount,
      DcfsMount::Start({.source = ServedDir(file),
                        .mountpoint = std::string(kMnt),
                        .cache_db = absl::StrCat("/cache/", file, ".db")}));
  ASSERT_OK_AND_ASSIGN(FileRun dcfs,
                       RunFile(absl::StrCat(kMnt, "/", file), file));
  EXPECT_THAT(mount->Unmount(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string log, mount->Log());
  Verdict verdict = Judge(native.result, dcfs.result,
                          /*known_backing_failures=*/{});
  absl::PrintF(
      "SQLITE-SUMMARY file=%s native_seconds=%.1f dcfs_seconds=%s "
      "verdict=%s\n",
      file, native.seconds, absl::StrFormat("%.1f", dcfs.seconds),
      VerdictName(verdict));
  EXPECT_EQ(std::string_view(VerdictName(verdict)), "same")
      << file << ": " << VerdictName(verdict) << ": native "
      << native.result.errors << " errors of " << native.result.tests_run
      << " tests, dcfs " << dcfs.result.errors << " errors of "
      << dcfs.result.tests_run << " tests; the daemon's log:\n"
      << log;
  EXPECT_THAT(ErrorLines(log), ::testing::IsEmpty())
      << file << ": dcfs logged an error; the daemon's log:\n"
      << log;
}

// gtest names are alphanumeric: select1.test is select1_test.
INSTANTIATE_TEST_SUITE_P(Files, SqliteFileTest, ::testing::ValuesIn(Files()),
                         [](const ::testing::TestParamInfo<std::string> &info) {
                           return absl::StrReplaceAll(info.param, {{".", "_"}});
                         });

}  // namespace
}  // namespace dcfs
