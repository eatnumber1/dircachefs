// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of the syscall-trace gate: the real guest/strace_lib.sh reducer
// and golden comparison over canned `strace -f -y` output. The reduction must
// classify each syscall (a backing path, the cache database, /dev/fuse,
// /proc, a descriptor of an object opened by handle, a path that is none of
// those), and a golden that differs from the observed trace must fail with
// the diff printed. Without this, a reducer that dropped everything would
// pass every golden of an empty trace. Runs under the declared busybox.
// Environment, from BUILD.bazel: BUSYBOX, LIB_SH, STRACE_LIB.
#include <exception>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/busybox_shell.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {
namespace {

using ::dcfs::TestEnvironmentValue;

using ::testing::Eq;
using ::testing::HasSubstr;
using ::testing::Not;

// A trace of every kind of syscall the reducer classifies.
constexpr char kRaw[] =
    "520   read(8</dev/fuse>, \"/\\0\\0\\0\\1\\0\\0\\0X\\0\\0\"...,"
    " 1052672) = 44\n"
    "520   poll([{fd=8</dev/fuse>, events=POLLIN}], 1, 0) = 0 (Time"
    "out)\n"
    "520   openat(3</src/t>, \"new\", O_WRONLY|O_CREAT|O_TRUNC|O_CL"
    "OEXEC, 0100666) = 10</src/t/new>\n"
    "520   statx(10</src/t/new>, \"\", AT_EMPTY_PATH, STATX_ALL, {s"
    "tx_mask=STATX_ALL, ...}) = 0\n"
    "520   open_by_handle_at(3</src/t>, {handle_bytes=8, handle_typ"
    "e=1, f_handle=\"\\x11\"}, O_RDONLY|O_PATH) = 9</>\n"
    "520   ioctl(9</>, FS_IOC_GETVERSION, 0x7ffd) = 0\n"
    "520   openat(AT_FDCWD</>, \"/proc/self/fd/9\", O_RDONLY|O_CLOE"
    "XEC) = 11</>\n"
    "520   openat(AT_FDCWD</>, \"/proc/1118/task/1118/status\", O_R"
    "DONLY) = 9</proc/1118/task/1118/status>\n"
    "520   read(9</proc/1118/task/1118/status>, \"Name:\\tchmod\\n"
    "\"..., 1024) = 1024\n"
    "520   fcntl(5</cache/dcfs.db>, F_SETLK, {l_type=F_RDLCK}) = 0"
    "\n"
    "520   pwrite64(5</cache/dcfs.db-wal>, \"\\0\\0\", 8, 0) = 8\n"
    "520   pwritev2(10</src/t/new>, [{iov_base=\"x\", iov_len=1}], 1, "
    "0, RWF_NOAPPEND) = 1\n"
    "520   getxattr(\"/proc/self/fd/9\", \"security.capability\", N"
    "ULL, 0) = -1 ENODATA (No data available)\n"
    "520   openat(AT_FDCWD</>, \"/etc/passwd\", O_RDONLY) = 12</etc"
    "/passwd>\n"
    "520   statx(AT_FDCWD</>, \"relative\", 0, STATX_ALL, 0x7ffd) ="
    " -1 ENOENT (No such file or directory)\n"
    "520   unlinkat(AT_FDCWD</>, \"/src/t/victim\", 0) = 0\n"
    "520   write(8</dev/fuse>, \"/x\", 2) = 2\n"
    "520   write(2</tmp/dcfs-2.log>, \"I1007 sqlite3_step: BEGIN\","
    " 25) = 25\n"
    "520   fsync(5</cache/dcfs.db-wal>) = 0\n"
    "520   syncfs(3</src/t>)             = 0\n"
    "520   mmap(NULL, 4096, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_A"
    "NONYMOUS, -1, 0) = 0x7f00\n";

// The vptr probe of UBSan's runtime (compiler-rt's IsAccessibleMemoryRange):
// pipe2, fcntl F_GETFL, fcntl F_SETFL O_NONBLOCK, write of 16 bytes, close,
// close, once per new (static type, dynamic type) pair. Under
// DCFS_SANITIZER=ubsan exactly that sequence is kind "sanitizer", which the
// golden leaves out; without it, or for any other use of a pipe, the lines
// stay "other" and fail a golden.
constexpr char kProbe[] =
    "520   read(8</dev/fuse>, \"/\\0\\0\\0\\1\\0\\0\\0X\\0\\0\"...,"
    " 1052672) = 44\n"
    "520   pipe2([11<pipe:[1358]>, 12<pipe:[1358]>], 0) = 0\n"
    "520   fcntl(12<pipe:[1358]>, F_GETFL)   = 0x1 (flags O_WRONLY)"
    "\n"
    "520   fcntl(12<pipe:[1358]>, F_SETFL, O_WRONLY|O_NONBLOCK) = 0"
    "\n"
    "520   write(12<pipe:[1358]>, \"\\0\\0\\0\\0\\0\\0\\0\\0 xq\\32"
    "3\\263U\\0\\0\", 16) = 16\n"
    "520   close(11<pipe:[1358]>)            = 0\n"
    "520   close(12<pipe:[1358]>)            = 0\n"
    "520   openat(3</src/t>, \"new\", O_RDONLY) = 10</src/t/new>\n";

// Any other use of a pipe, under UBSan too, is still "other": a daemon that
// opens a pipe of its own, writes a different size, or leaves one open.
constexpr char kMine[] =
    "520   pipe2([11<pipe:[7]>, 12<pipe:[7]>], O_CLOEXEC) = 0\n"
    "520   write(12<pipe:[7]>, \"abcdefgh\", 8) = 8\n"
    "520   write(12<pipe:[7]>, \"\\0\\0\\0\\0\\0\\0\\0\\0 xq\\323\\"
    "263U\\0\\0\", 16) = 16\n"
    "520   read(11<pipe:[7]>, \"abcdefgh\", 4096) = 8\n"
    "520   fcntl(12<pipe:[7]>, F_SETFD, FD_CLOEXEC) = 0\n"
    "520   close(11<pipe:[7]>)               = 0\n";

class StraceLibTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        BusyboxShell shell,
        BusyboxShell::Create({"awk", "basename", "cat", "cp", "cut", "diff",
                              "dirname", "grep", "head", "mkdir", "rm", "sed",
                              "sh", "sort", "tr", "uniq", "wc"}));
    shell_.emplace(std::move(shell));
    Write("raw", kRaw);
    Write("probe", kProbe);
    Write("mine", kMine);
  }

  void Write(const std::string &name, const std::string &contents) {
    ASSERT_THAT(Shell().WriteFile(name, contents), absl_testing::IsOk());
  }

  // Runs `body` in the work directory after sourcing guest/lib.sh quietly and
  // guest/strace_lib.sh, FAILED being 0 after each; its standard output.
  std::string Run(const std::string &body,
                  const std::vector<std::pair<std::string, std::string>>
                      &environment = {}) {
    absl::StatusOr<std::string> out =
        Shell().Output(absl::StrCat(R"(
FAILED=0
. "$1" >/dev/null 2>&1 || true
FAILED=0
. "$2"
cd "$3"
)",
                                    body),
                       {TestEnvironmentValue("LIB_SH"),
                        TestEnvironmentValue("STRACE_LIB"), Shell().work()},
                       environment);
    EXPECT_THAT(out, absl_testing::IsOk());
    return out.ok() ? *out : "";
  }

  // The lines of a golden check's setup: the reduction of the raw trace and
  // the golden files of an operation "op" in $STRACE_DIR.
  static constexpr char kGoldenSetup[] = R"(
export STRACE_DIR="$PWD/strace"
mkdir "$STRACE_DIR"
strace_reduce /src/t /cache <raw >"$STRACE_DIR/op.all"
strace_backing <"$STRACE_DIR/op.all" >"$STRACE_DIR/op.trace"
strace_counts <"$STRACE_DIR/op.all" >"$STRACE_DIR/op.counts"
cp raw "$STRACE_DIR/op.raw"
)";

  // The shell SetUp made; the tests do not run if it failed.
  BusyboxShell &Shell() {
    if (!shell_.has_value()) std::terminate();
    return *shell_;
  }

  std::optional<BusyboxShell> shell_;
};

TEST_F(StraceLibTest, EverySyscallIsClassified) {
  EXPECT_THAT(Run("strace_reduce /src/t /cache <raw"),
              Eq("read(fuse)\n"
                 "poll(fuse)\n"
                 "openat(backing)\n"
                 "statx(backing)\n"
                 "open_by_handle_at(backing)\n"
                 "ioctl(backing)\n"
                 "openat(procfd)\n"
                 "openat(proc)\n"
                 "read(proc)\n"
                 "fcntl(cache)\n"
                 "pwrite64(cache)\n"
                 "pwritev2(backing)\n"
                 "getxattr(procfd) !ENODATA\n"
                 "openat(other)\n"
                 "statx(other) !ENOENT\n"
                 "unlinkat(backing)\n"
                 "write(fuse)\n"
                 "write(log)\n"
                 "fsync(cache)\n"
                 "syncfs(backing)\n"));
}

// The I/O counters of a disk are no backing file; any other call on one, or a
// read of another file below /sys, still counts as one.
TEST_F(StraceLibTest, ADisksCountersAreAKindOfTheirOwn) {
  Write("stat",
        "520   pread64(9</sys/devices/pci0000:00/virtio2/block/vdc/stat>, "
        "\"  5\"..., 512, 0) = 153\n"
        "520   close(9</sys/devices/pci0000:00/virtio2/block/vdc/stat>) = 0\n"
        "520   pread64(9</sys/devices/pci0000:00/virtio2/block/vdc/dev>, "
        "\"254:32\\n\", 512, 0) = 7\n"
        "520   pread64(9</d1/stat>, \"x\", 512, 0) = 1\n");
  EXPECT_THAT(Run("strace_reduce /src/t /cache <stat"),
              Eq("pread64(diskstat)\n"
                 "close(backing)\n"
                 "pread64(backing)\n"
                 "pread64(backing)\n"));
  EXPECT_THAT(Run("strace_reduce /src/t /cache <stat | strace_backing"),
              Not(HasSubstr("diskstat")));
}

// dcfs reads SOURCE through a clone of its mount, whose objects strace -y
// shows from the clone's root: a descriptor with an absolute path that is not
// the cache's, /proc's or /dev's is a backing one.
TEST_F(StraceLibTest, ADescriptorOfTheCloneIsBacking) {
  Write("clone",
        "520   getdents64(13</d1>, 0x5500, 32768) = 0\n"
        "520   fstatfs(14</>, {f_type=EXT2_SUPER_MAGIC}) = 0\n"
        "520   fstat(15</cache/dcfs.db>, {st_mode=S_IFREG}) = 0\n"
        "520   close(16</dev/null>) = 0\n"
        "520   close(17<pipe:[7]>) = 0\n");
  EXPECT_THAT(Run("strace_reduce /src/t /cache <clone"),
              Eq("getdents64(backing)\n"
                 "fstatfs(backing)\n"
                 "fstat(cache)\n"
                 "close(other)\n"
                 "close(other)\n"));
}

TEST_F(StraceLibTest, BackingProcfdAndOtherLinesAreKeptTheRestDropped) {
  EXPECT_THAT(Run("strace_reduce /src/t /cache <raw | strace_backing"),
              Eq("openat(backing)\n"
                 "statx(backing)\n"
                 "open_by_handle_at(backing)\n"
                 "ioctl(backing)\n"
                 "openat(procfd)\n"
                 "pwritev2(backing)\n"
                 "getxattr(procfd) !ENODATA\n"
                 "openat(other)\n"
                 "statx(other) !ENOENT\n"
                 "unlinkat(backing)\n"
                 "syncfs(backing)\n"));
}

TEST_F(StraceLibTest, CountsPerKind) {
  EXPECT_THAT(Run("strace_reduce /src/t /cache <raw | strace_counts | "
                  "tr '\\n' ' '"),
              Eq("backing 7 procfd 2 other 2 cache 3 proc 2 fuse 3 log 1 "
                 "sanitizer 0 sync 2 "));
}

TEST_F(StraceLibTest, AnIdenticalGoldenPasses) {
  EXPECT_THAT(Run(absl::StrCat(kGoldenSetup, R"(
out=$(strace_golden same op <"$STRACE_DIR/op.trace")
echo "$out"
echo "FAILED=$FAILED"
)")),
              Eq("TEST same PASS\nFAILED=0\n"));
}

TEST_F(StraceLibTest, ADifferingGoldenFailsAndPrintsTheDiff) {
  // The golden without one line of the observed trace. strace_golden ran in
  // a subshell for the output; it runs again here for FAILED.
  std::string out = Run(absl::StrCat(kGoldenSetup, R"(
grep -v '^statx(backing)$' "$STRACE_DIR/op.trace" >golden
out=$(strace_golden dropped op <golden; echo "FAILED=$FAILED")
echo "$out"
strace_golden dropped op <golden >/dev/null || true
echo "FAILED=$FAILED"
)"));
  EXPECT_THAT(out, testing::ContainsRegex(
                       "(^|\n)TEST dropped FAIL \\(backing syscalls differ"))
      << "differing golden did not fail: " << out;
  EXPECT_THAT(out, HasSubstr("\n+statx(backing)\n"))
      << "the diff does not show the missing line: " << out;
  EXPECT_THAT(out, testing::EndsWith("\nFAILED=1\nFAILED=1\n"))
      << "FAILED after a differing golden";
}

TEST_F(StraceLibTest, BudgetsFailAboveAndPassAtOrBelow) {
  // Counts above a budget fail, naming both numbers; equal or below pass; an
  // operation without a budget fails.
  Write("counts", "backing 6\nprocfd 2\nsync 2\nsql_stmts 10\n");
  Write("budgets",
        "# comment\nop backing 6\nop procfd 2\nop sync 2\nop sql_stmts 10\n"
        "other backing 0\n");
  Write("loose", "op backing 7\nop sync 3\nop sql_stmts 11\n");
  Write("tight", "op backing 5\nop procfd 2\nop sync 2\nop sql_stmts 10\n");
  EXPECT_THAT(Run(R"(
strace_budget_compare budgets counts op
echo "equal=$?"
strace_budget_compare loose counts op
echo "loose=$?"
out=$(strace_budget_compare tight counts op)
echo "tight=$?"
echo "$out"
strace_budget_compare budgets counts nobudget >/dev/null
echo "nobudget=$?"
)"),
              Eq("equal=0\nloose=0\ntight=1\n"
                 "op backing: count rose from 5 to 6; raising a budget is a "
                 "deliberate edit of syscall_budgets.txt whose commit says "
                 "why\nnobudget=1\n"));
}

TEST_F(StraceLibTest, BudgetsAreJudgedInThePlainBuildOnly) {
  // A count above its budget fails in the plain build (neither DCFS_SANITIZER
  // nor DCFS_COVERAGE set); under asan, ubsan or coverage it returns 0 without
  // comparing (russ, 2026-12-20).
  Write("counts", "backing 7\n");
  Write("budgets", "op backing 6\n");
  constexpr char kBody[] =
      "out=$(strace_budget_compare budgets counts op 2>&1); echo \"status=$?\";"
      " echo \"$out\"";
  EXPECT_THAT(Run(kBody, {{"DCFS_SANITIZER", ""}, {"DCFS_COVERAGE", ""}}),
              testing::StartsWith("status=1\nop backing: count rose from 6 to "
                                  "7;"));
  for (const auto &[name, value] :
       std::vector<std::pair<std::string, std::string>>{
           {"DCFS_SANITIZER", "asan"},
           {"DCFS_SANITIZER", "ubsan"},
           {"DCFS_COVERAGE", "1"}}) {
    EXPECT_THAT(Run(kBody, {{name, value}}), Eq("status=0\n\n"))
        << name << "=" << value;
  }
}

TEST_F(StraceLibTest, AToleranceAllowsThatPercentageAboveTheBudgetAndNoMore) {
  // A tolerance (CPU time is not an exact count) is a percentage of the
  // budget added to it: a count within it passes, one past it fails and the
  // message names it. Integer arithmetic only (10 * 1.15 is not 11.5 in a
  // double); a tolerance of 0 is the exact comparison.
  Write("tbudgets", "cpu cpu_us 1000\ncpu io_ops 10\n");
  Write("tcounts", "cpu_us 1150\nio_ops 10\n");
  Write("tcounts_past", "cpu_us 1151\nio_ops 10\n");
  EXPECT_THAT(Run(R"(
strace_budget_compare tbudgets tcounts cpu cost.txt 15
echo "at=$?"
out=$(strace_budget_compare tbudgets tcounts_past cpu cost.txt 15)
echo "past=$?"
echo "$out"
strace_budget_compare tbudgets tcounts_past cpu cost.txt 16
echo "wider=$?"
strace_budget_compare tbudgets tcounts_past cpu cost.txt 0 >/dev/null
echo "zero=$?"
)"),
              Eq("at=0\npast=1\n"
                 "cpu cpu_us: count rose from 1000 to 1151, past the 15% "
                 "tolerance; raising a budget is a deliberate edit of "
                 "cost.txt whose commit says why\nwider=0\nzero=1\n"));
}

constexpr char kPlainProbe[] =
    "read(fuse)\n"
    "pipe2(other)\n"
    "fcntl(other)\n"
    "fcntl(other)\n"
    "write(other)\n"
    "close(other)\n"
    "close(other)\n"
    "openat(backing)\n";

TEST_F(StraceLibTest, TheVptrProbeIsOtherWithoutUbsan) {
  EXPECT_THAT(
      Run("strace_reduce /src/t /cache <probe", {{"DCFS_SANITIZER", ""}}),
      Eq(kPlainProbe))
      << "probe without a sanitizer";
  EXPECT_THAT(
      Run("strace_reduce /src/t /cache <probe", {{"DCFS_SANITIZER", "asan"}}),
      Eq(kPlainProbe))
      << "probe under asan";
}

TEST_F(StraceLibTest, TheVptrProbeIsSanitizerUnderUbsanLeftOutOfTheGolden) {
  std::vector<std::pair<std::string, std::string>> ubsan = {
      {"DCFS_SANITIZER", "ubsan"}};
  EXPECT_THAT(Run("strace_reduce /src/t /cache <probe", ubsan),
              Eq("read(fuse)\n"
                 "pipe2(sanitizer)\n"
                 "fcntl(sanitizer)\n"
                 "fcntl(sanitizer)\n"
                 "write(sanitizer)\n"
                 "close(sanitizer)\n"
                 "close(sanitizer)\n"
                 "openat(backing)\n"));
  EXPECT_THAT(Run("strace_reduce /src/t /cache <probe | strace_backing", ubsan),
              Eq("openat(backing)\n"))
      << "probe in the golden lines under ubsan";
  EXPECT_THAT(Run("strace_reduce /src/t /cache <probe | strace_counts | "
                  "tr '\\n' ' '",
                  ubsan),
              Eq("backing 1 procfd 0 other 0 cache 0 proc 0 fuse 1 log 0 "
                 "sanitizer 6 sync 0 "))
      << "counts under ubsan";
}

TEST_F(StraceLibTest, OnlyTheProbesExactSequenceIsSanitizer) {
  EXPECT_THAT(Run("strace_reduce /src/t /cache <mine | tr '\\n' ' '",
                  {{"DCFS_SANITIZER", "ubsan"}}),
              Eq("pipe2(other) write(other) write(other) read(other) "
                 "fcntl(other) close(other) "))
      << "a daemon's own pipe under ubsan";
}

}  // namespace
}  // namespace dcfs
