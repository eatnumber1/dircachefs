// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the reclaim checks do with /proc/vmstat. `testutil reclaim-counters`,
// `reclaim-report` and `reclaim-check` (tools/base/testutil.c) are the one
// place that names the counters: guest/init's sampler and MEM line, lib.sh's
// require_no_reclaim and guest/systemd_run.sh call them. A kernel without
// CONFIG_VM_EVENT_COUNTERS prints no pgscan_kswapd and no pgscan_direct line,
// and a sum over lines that are not there is 0, which passed every check that
// nothing was reclaimed. Each of the two missing is an error that names it,
// not a sum. The real testutil, lib.sh and guest/init's mem_report run here
// over canned /proc/vmstat files (VMSTAT_FILE). Environment, from BUILD.bazel:
// BUSYBOX, TESTUTIL, LIB_SH, INIT, SYSTEMD_RUN.
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/busybox_shell.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {
namespace {

using ::testing::Eq;
using ::testing::HasSubstr;
using ::testing::Not;

constexpr std::string_view kFull =
    "nr_free_pages 5\npgscan_kswapd 10\npgscan_direct 3\n"
    "pgscan_khugepaged 100\nslabs_scanned 7\n";

std::string ReadText(std::string_view variable) {
  absl::StatusOr<std::string> text =
      ReadFileToString(TestEnvironmentValue(variable));
  if (!text.ok()) {
    ADD_FAILURE() << variable << ": " << text.status();
    return "";
  }
  return *std::move(text);
}

class ReclaimCountersTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        BusyboxShell shell,
        BusyboxShell::Create({"cat", "dirname", "grep", "head", "sed"}));
    shell_ = std::make_unique<BusyboxShell>(std::move(shell));
    ASSERT_OK_AND_ASSIGN(std::string testutil,
                         syscalls::realpath(TestEnvironmentValue("TESTUTIL")));
    // The guest has testutil on its PATH; here it is a function of the shell.
    shell_->AddFunction("testutil", absl::StrCat("'", testutil, "' \"$@\""));
    ASSERT_THAT(shell_->WriteFile("vmstat", kFull), absl_testing::IsOk());
  }

  // A /proc/vmstat of `text`, the file VMSTAT_FILE names.
  std::string Vmstat(std::string_view name, std::string_view text) {
    EXPECT_THAT(shell_->WriteFile(name, text), absl_testing::IsOk());
    return shell_->Path(name);
  }

  // Runs `script` with VMSTAT_FILE the file `vmstat` names; what it prints,
  // then "rc=<status>" of its last command.
  std::string Run(std::string_view script, std::string_view vmstat,
                  const std::vector<std::string> &args = {}) {
    // Output gives the shell an environment of its own, so testutil would
    // have no LLVM_PROFILE_FILE and the coverage run would lose its profile:
    // pass it on where the test has it.
    std::vector<std::pair<std::string, std::string>> environment;
    if (!vmstat.empty()) {
      environment.emplace_back("VMSTAT_FILE", std::string(vmstat));
    }
    std::string profile = TestEnvironmentValue("LLVM_PROFILE_FILE");
    if (!profile.empty()) {
      environment.emplace_back("LLVM_PROFILE_FILE", profile);
    }
    absl::StatusOr<std::string> out = shell_->Output(
        absl::StrCat(script, "\necho rc=$?\n"), args, environment);
    EXPECT_THAT(out, absl_testing::IsOk());
    return out.ok() ? *out : "";
  }

  // lib.sh's require_no_reclaim over `vmstat`, with the base `base` (as init
  // exports RECLAIM_BASE: "<pages> <slabs>").
  std::string RequireNoReclaim(const std::string &vmstat, std::string base) {
    return Run(R"sh(
      FAILED=0
      . "$1" >/dev/null 2>&1 || true
      FAILED=0
      RECLAIM_BASE=$2
      require_no_reclaim no-reclaim
      echo "FAILED=$FAILED"
    )sh",
               vmstat, {TestEnvironmentValue("LIB_SH"), std::move(base)});
  }

  // guest/init's mem_report, cut out of it, over `vmstat`: the sampler's last
  // line is canned, and what the kernel log and oops scans would add is
  // nothing.
  // `no_testutil`: testutil is a command that fails and prints nothing, as
  // where a guest's initramfs has none.
  std::string MemReport(const std::string &vmstat, std::string base,
                        bool no_testutil = false) {
    std::string init = ReadText("INIT");
    size_t start = init.find("\nmem_report() {\n");
    size_t end = init.find("\n}\n", start);
    EXPECT_NE(start, std::string::npos);
    EXPECT_NE(end, std::string::npos);
    EXPECT_THAT(shell_->WriteFile("memstat", "MEM total=1 samples=1\n"),
                absl_testing::IsOk());
    EXPECT_THAT(
        shell_->WriteFile("mem_report.sh", init.substr(start, end + 3 - start)),
        absl_testing::IsOk());
    return Run(R"sh(
      . "$1"
      MEMSTAT=$2 RECLAIM_BASE=$3 MEM_SAMPLER_PID=
      kill() { return 0; }
      dmesg() { return 0; }
      kernel_oops() { return 0; }
      if [ -n "$4" ]; then testutil() { return 127; }; fi
      mem_report
    )sh",
               vmstat,
               {shell_->Path("mem_report.sh"), shell_->Path("memstat"),
                std::move(base), no_testutil ? "1" : ""});
  }

  // Set by SetUp, before any test body runs.
  absl_nullable std::unique_ptr<BusyboxShell> shell_;
};

TEST_F(ReclaimCountersTest, TheTwoPageCountersAreSummedAndSlabsAreAlongside) {
  EXPECT_THAT(Run("testutil reclaim-counters", shell_->Path("vmstat")),
              Eq("13 7\nrc=0\n"));
}

TEST_F(ReclaimCountersTest, ASlabCounterThatIsMissingReadsZeroAndFailsNothing) {
  std::string no_slabs =
      Vmstat("no_slabs", "pgscan_kswapd 10\npgscan_direct 3\n");
  EXPECT_THAT(Run("testutil reclaim-counters", no_slabs), Eq("13 0\nrc=0\n"));
}

TEST_F(ReclaimCountersTest, EachMissingPageCounterIsNamedAndFails) {
  std::string no_direct = Vmstat("no_direct", "pgscan_kswapd 10\n");
  std::string out = Run("testutil reclaim-counters", no_direct);
  EXPECT_THAT(out, HasSubstr("KERNEL-OOPS: /proc/vmstat of this kernel has no "
                             "pgscan_direct line"));
  EXPECT_THAT(out, HasSubstr("rc=1"));
  EXPECT_THAT(out, Not(HasSubstr("pgscan_kswapd")))
      << "it names the counter that is there";

  std::string no_kswapd = Vmstat("no_kswapd", "pgscan_direct 3\n");
  out = Run("testutil reclaim-counters", no_kswapd);
  EXPECT_THAT(out, HasSubstr("has no pgscan_kswapd line"));
  EXPECT_THAT(out, HasSubstr("rc=1"));

  std::string neither = Vmstat("neither", "nr_free_pages 5\nslabs_scanned 7\n");
  out = Run("testutil reclaim-counters", neither);
  EXPECT_THAT(out, HasSubstr("has no pgscan_kswapd and pgscan_direct line"));
  EXPECT_THAT(out, HasSubstr("rc=1"));
}

TEST_F(ReclaimCountersTest, WithoutVmstatFileTheKernelsOwnIsRead) {
  // This machine's /proc/vmstat: its counters, or the line that names the one
  // it lacks. Either way the program has read the real file.
  std::string out = Run("testutil reclaim-counters", "");
  EXPECT_THAT(
      out,
      testing::AnyOf(testing::MatchesRegex("[0-9]+ [0-9]+\nrc=0\n"),
                     testing::MatchesRegex("KERNEL-OOPS: .*has no .*\nrc=1\n")))
      << out;
}

TEST_F(ReclaimCountersTest, TheReportHasTheReadingsAndTheBase) {
  EXPECT_THAT(Run("testutil reclaim-report 6 2", shell_->Path("vmstat")),
              Eq("reclaim_scans=7 slabs_scanned=5 pgscan_now=13 pgscan_base=6\n"
                 "rc=0\n"));
}

TEST_F(ReclaimCountersTest, RequireNoReclaimPassesAndShowsItsNumbers) {
  std::string out = RequireNoReclaim(shell_->Path("vmstat"), "13 0");
  EXPECT_THAT(out, HasSubstr("require_no_reclaim: no-reclaim: pgscan 13, base "
                             "13\nTEST no-reclaim PASS\n"));
  EXPECT_THAT(out, HasSubstr("FAILED=0"));
}

TEST_F(ReclaimCountersTest, RequireNoReclaimFailsOnReclaimNamingThePages) {
  std::string out = RequireNoReclaim(shell_->Path("vmstat"), "6 0");
  EXPECT_THAT(out, HasSubstr("TEST no-reclaim FAIL (7 pages reclaimed (pgscan "
                             "13, base 6); fix: raise the target's mem;"));
  EXPECT_THAT(out, HasSubstr("FAILED=1"));
}

TEST_F(ReclaimCountersTest, RequireNoReclaimFailsOnAMissingCounterNamingIt) {
  std::string no_direct = Vmstat("no_direct", "pgscan_kswapd 10\n");
  std::string out = RequireNoReclaim(no_direct, "10 0");
  EXPECT_THAT(out, HasSubstr("TEST no-reclaim FAIL (/proc/vmstat of this "
                             "kernel has no pgscan_direct line"));
  EXPECT_THAT(out, HasSubstr("FAILED=1"));
}

TEST_F(ReclaimCountersTest, TheMemLineCarriesTheCountersAndTheBase) {
  EXPECT_THAT(MemReport(shell_->Path("vmstat"), "6 2"),
              Eq("MEM total=1 samples=1 reclaim_scans=7 slabs_scanned=5 "
                 "pgscan_now=13 pgscan_base=6\nrc=0\n"));
}

TEST_F(ReclaimCountersTest, AMissingCounterIsAKernelOopsLineOfTheRun) {
  std::string no_kswapd = Vmstat("no_kswapd", "pgscan_direct 3\n");
  std::string out = MemReport(no_kswapd, "0 0");
  EXPECT_THAT(out, HasSubstr("MEM total=1 samples=1\nKERNEL-OOPS: "
                             "/proc/vmstat of this kernel has no pgscan_kswapd "
                             "line"));
  EXPECT_THAT(out, Not(HasSubstr("reclaim_scans=")));
}

TEST_F(ReclaimCountersTest, ATestutilThatGivesNoLineIsAKernelOopsLineToo) {
  std::string out =
      MemReport(shell_->Path("vmstat"), "6 2", /*no_testutil=*/true);
  EXPECT_THAT(out, HasSubstr("MEM total=1 samples=1\nKERNEL-OOPS: testutil "
                             "reclaim-report gave no line\n"));
  EXPECT_THAT(out, Not(HasSubstr("reclaim_scans=")));
}

TEST_F(ReclaimCountersTest, AnUnreadableVmstatIsAKernelOopsLineToo) {
  std::string out = Run("testutil reclaim-counters", shell_->Path("none"));
  EXPECT_THAT(out, HasSubstr("KERNEL-OOPS: "));
  EXPECT_THAT(out, HasSubstr("could not be read"));
  EXPECT_THAT(out, HasSubstr("rc=1"));
}

// A command that is not one of testutil's, of each number of arguments the
// reclaim commands take, is refused (the usage text), and so is a reclaim
// command without its arguments.
TEST_F(ReclaimCountersTest, WrongCommandsAreRefused) {
  for (std::string_view command :
       {"testutil no-such-command", "testutil no-such-command a",
        "testutil no-such-command a b", "testutil reclaim-check",
        "testutil reclaim-report 1", "testutil reclaim-counters 1"}) {
    EXPECT_THAT(
        Run(absl::StrCat(command, " 2>/dev/null"), shell_->Path("vmstat")),
        Eq("rc=2\n"))
        << command;
  }
}

TEST_F(ReclaimCountersTest, OnlyTestutilNamesTheCounters) {
  for (std::string_view variable : {"INIT", "LIB_SH", "SYSTEMD_RUN"}) {
    EXPECT_THAT(ReadText(variable), Not(HasSubstr("pgscan_")))
        << variable << " names a reclaim counter itself";
  }
}

}  // namespace
}  // namespace dcfs
